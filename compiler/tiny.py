#!/usr/bin/env python3
"""Compiles Tiny, a small language with the syntax of Python, to C.

    python3 tiny.py run FILE [ARGS]   compile and run main()
    python3 tiny.py test FILE         compile and run every test_...()
    python3 tiny.py build FILE EXE    compile to a program
    python3 tiny.py module FILE       compile the @export functions to a module next to FILE, for this Python to import
    python3 tiny.py c FILE            print the C code
    python3 tiny.py check FILE < TEXT print all problems of a file that may not be saved yet, for an editor

Needs Python 3.12 or newer, and clang. Covers numbers, text, lists, dictionaries, tuples, structs, enums,
`T | None`, errors, functions, generics, tasks, locks, network servers and modules for Python.

Ownership: a list or dictionary, or a struct with one inside, always has exactly one owner.
  b = a            moves it, and `a` can no longer be used
  row = rows[0]    names a part: a read-only view, lost once `rows` may have moved or freed it
  f(a)             lends it, `f(mut a)` lets f change it, and a `move` parameter takes it over
Everything else copies by itself. Text shares its memory and counts its users.
What a task borrows stays unchanged until its `with tasks()` block has ended.

Files: `import shapes` or `from shapes import area` reads shapes.tiny from the same folder. In here, its names are
`shapes.area` and so on, and line 7 of the second file is 1_000_007.
"""
import ast
import copy
import functools
import io
import json
import keyword
import os
import re
import subprocess
import sys
import sysconfig
import tempfile
import tokenize
import zipfile
from dataclasses import dataclass, replace
from pathlib import Path

if sys.version_info < (3, 12):
    sys.exit("tiny.py needs Python 3.12 or newer")

# No fused multiply-add: it would change results compared with Python, and be an unfair edge over Rust.
CLANG = ["clang", "-O3", "-std=gnu11", "-ffp-contract=off", "-fno-math-errno", "-w", "-pthread"]

I64, U64, U8, F64, BOOL, NONE = ("i64",), ("u64",), ("u8",), ("f64",), ("bool",), ("None",)
STR, BYTES = ("str",), ("bytes",)
STRS = ("list", STR)
CONN, LISTENER = ("net.Conn",), ("net.Listener",)
SINGLE = {"Lock", "Task", "net.Conn", "net.Listener"}      # these have one owner and cannot even be copied on request
MADE = {"str", "bytes", "list", "dict", "tuple", "?", *SINGLE}
SCALARS = {I64: "int64_t", U64: "uint64_t", U8: "uint8_t", F64: "double", BOOL: "bool", NONE: "void"}
LIMITS = {I64: (-2 ** 63, 2 ** 63 - 1), U64: (0, 2 ** 64 - 1), U8: (0, 255)}
CODES = {I64: "ql", U64: "QL", U8: "B", F64: "d"}      # how Python arrays name these types
NUMPY = {I64: "int64", U64: "uint64", U8: "uint8", F64: "float64"}
SUFFIX = {I64: "", U64: "_u64", U8: "_u8"}
MODULES = {"math", "fs", "utf8", "heapq", "net", "time"}
MATH = {"sqrt", "sin", "cos", "exp", "log"}
BUILTINS = {"i64", "u64", "u8", "f64", "bool", "str", "bytes", "list", "dict", "tuple", "print", "len", "range", "enumerate",
            "sorted", "min", "max", "abs", "chr", "exit", "eprint", "Error", "tasks", "Lock", "Task", "Span", *MODULES}
RESERVED = {*BUILTINS, "ValueError", "IoError"}
OPERATORS = {ast.Add: "+", ast.Sub: "-", ast.Mult: "*", ast.Div: "/", ast.FloorDiv: "//", ast.Mod: "%", ast.Pow: "**"}
OPERATOR_METHODS = {"+": "__add__", "-": "__sub__", "*": "__mul__", "/": "__truediv__",
                    "//": "__floordiv__", "%": "__mod__", "**": "__pow__"}
COMPARISONS = {ast.Lt: ("<", "__lt__"), ast.LtE: ("<=", "__le__"), ast.Gt: (">", "__gt__"),
               ast.GtE: (">=", "__ge__"), ast.Eq: ("==", "__eq__"), ast.NotEq: ("!=", "__ne__")}
TEXT_METHODS = {  # name: (types of the arguments, how many it needs, result, C function)
    "lower": ((), 0, STR, "rt_lower"), "strip": ((STR,), 0, STR, "rt_strip"), "compact": ((), 0, STR, "rt_compact"),
    "split": ((STR, I64), 0, STRS, "rt_split"), "splitlines": ((), 0, STRS, "rt_splitlines"),
    "join": ((STRS,), 1, STR, "rt_join"), "startswith": ((STR,), 1, BOOL, "rt_startswith"),
    "endswith": ((STR,), 1, BOOL, "rt_endswith")}

# Written in the language itself, and only compiled if used. The same steps as Python's heapq, so ties end up in the same order.
FILE_LINES = 1_000_000      # shortcut: at most 999 files of fewer lines than this, keep (file, line) pairs beyond that
LIBRARY_LINE = 1000 * FILE_LINES
MAIN = "def."      # starts the full names of the main file, because no imported file can be called `def`
LIBRARY = '''
error ValueError:
    message: str
error IoError:
    message: str
def rise[T](mut heap: list[T], start: i64):
    at = start
    while at > 0 and heap[at] < heap[(at - 1) // 2]:
        up = (at - 1) // 2
        heap[at], heap[up] = heap[up], heap[at]
        at = up
def heappush[T](mut heap: list[T], move item: T):
    heap.append(item)
    heapq.rise(mut heap, len(heap) - 1)
def heappop[T](mut heap: list[T]) -> T:
    top = heap.pop()
    if len(heap) == 0:
        return top
    heap[0], top = top, heap[0]
    at = 0
    while 2 * at + 1 < len(heap):
        child = 2 * at + 1
        if child + 1 < len(heap) and not heap[child] < heap[child + 1]:
            child += 1
        heap[at], heap[child] = heap[child], heap[at]
        at = child
    heapq.rise(mut heap, at)
    return top
'''


class CompileError(Exception):
    def __init__(self, line, message, node=None):
        super().__init__(message)
        self.line, self.node, self.file = line, node, None      # node: the exact part to underline in an editor


@dataclass
class File:
    path: str
    lines: list
    asked: ast.AST | None      # the import that asked for it


class Names(ast.NodeTransformer):
    """Turns the names in one file into full names, which are the same in all files."""

    def __init__(self, names):
        self.names, self.kept = names, set()      # name here -> full name, or for an imported file {name there: full name}

    def full(self, name, node):
        full = self.names.get(name, name)
        if isinstance(full, dict):
            raise CompileError(node.lineno, f"`{name}` is a file that was imported, so it can only be used as in `{name}.something`", node)
        return full

    def hide(self, names):
        names = set(names)
        self.names = {k: v for k, v in self.names.items() if k not in names}

    def visit_Name(self, node):
        if node not in self.kept:
            node.id = self.full(node.id, node)
        return node

    def visit_Attribute(self, node):
        file = self.names.get(node.value.id) if isinstance(node.value, ast.Name) else None
        if not isinstance(file, dict):
            return self.generic_visit(node)
        if node.attr not in file:
            raise CompileError(node.lineno, f"`{node.value.id}` does not define `{node.attr}`", node)
        return ast.copy_location(ast.Name(file[node.attr], node.ctx), node)

    def visit_MatchAs(self, node):
        node.name = node.name and self.full(node.name, node)
        return self.generic_visit(node)

    visit_ExceptHandler = visit_MatchAs

    def visit_FunctionDef(self, node):
        outer = self.names
        self.hide(p.name for p in node.type_params)
        node.args, node.returns = self.visit(node.args), node.returns and self.visit(node.returns)
        self.hide(p.arg for p in node.args.args)
        node.body = [self.visit(part) for part in node.body]
        self.names = outer
        return node

    def visit_Lambda(self, node):
        outer = self.names
        self.hide(p.arg for p in node.args.args)
        self.generic_visit(node)
        self.names = outer
        return node

    def visit_ClassDef(self, node):
        outer = self.names
        self.hide(p.name for p in node.type_params)
        for part in node.body:      # a field or a case may be called like something outside
            value = part.target if isinstance(part, ast.AnnAssign) else getattr(part, "value", None)
            self.kept.add(value.func if isinstance(value, ast.Call) else value)
        self.generic_visit(node)
        self.names = outer
        return node


@dataclass
class Value:
    c: str                # the C expression
    t: tuple              # its type, such as ("list", ("i64",)). ("?", T) stands for `T | None`
    paths: tuple = None   # where it may be stored, such as (("bodies", "[]", "pos"),); None for a fresh value
    mut: bool = False     # whether it may be changed
    name: str = None      # the variable it was reached through
    ref: bool = False     # for `T | None`: c is a pointer to the T, or NULL


def reaches(change, path):
    """Whether replacing what is at `change` can take away what is at `path`. "*" is anything further inside."""
    for a, b in zip(change, path):
        if "*" in (a, b):
            return True
        if a != b:
            return False
    return len(change) <= len(path)


def shorten(path):
    """Keep paths finite in loops such as `here = here.children[0]`."""
    if "*" in path:
        return path[:path.index("*") + 1]
    lists = [i for i, part in enumerate(path) if part == "[]"]
    return (*path[:lists[3]], "*") if len(lists) > 3 else path


def join(*states):
    """What is known where several ways through the code meet. None is a way that cannot be taken."""
    states = [s for s in states if s is not None]
    if not states:
        return None
    live = frozenset.intersection(*[s[0] for s in states])
    views = {name: tuple(sorted({p for s in states for p in s[1].get(name, ())})) for name in live if name in states[0][1]}
    return live, views, frozenset.intersection(*[s[2] for s in states]), frozenset.union(*[s[3] for s in states])


def show(t):
    if t[0] == "?":
        return f"{show(t[1])} | None"
    return t[0] + (f"[{', '.join(map(show, t[1:]))}]" if t[1:] else "")


def plain(name):
    """The name without its file."""
    return name.rpartition(".")[2]


def flat(t):
    name = {"?": "option", "tuple": f"tuple{len(t) - 1}"}.get(t[0], t[0]).replace(".", "$")
    return [name if t in SCALARS or t[0] in MADE else name + "_"] + [part for arg in t[1:] for part in flat(arg)]


def c_string(text):
    data = text if isinstance(text, bytes) else text.encode()
    return '"' + "".join(chr(b) if 32 <= b < 127 and b not in b'"\\?' else f"\\{b:03o}" for b in data) + '"'


def numbers(t):
    return t[0] == "list" and t[1] in CODES


@functools.cache
def lower_map():
    """Every character outside ASCII that .lower() changes, as a C table."""
    changes = [(c, [ord(x) for x in chr(c).lower()]) for c in range(128, 0x1F000) if chr(c).lower() != chr(c)]
    rows = ", ".join(f"{{{c}, {to[0]}, {to[1] if len(to) > 1 else 0}}}" for c, to in changes)
    return len(changes), f"static const uint32_t rt_lower_map[][3] = {{{rows}}};"


def prepare(source):
    """Make the source valid Python without moving anything.

    Returns it, the positions marked mut, move or view, the positions of `?`, the errors of each function
    by line, and the lines where a struct, enum or error starts."""
    lines = io.StringIO(source).readlines()
    marks, asks, raises, kinds, header = {}, set(), {}, {}, None
    tokens = list(tokenize.generate_tokens(io.StringIO(source).readline))

    def spot(row, col):
        return row, len(lines[row - 1][:col].encode())

    for i, token in enumerate(tokens[:-1]):
        (row, col), word, after = token.start, token.string, tokens[i + 1]
        line, new = lines[row - 1] if row <= len(lines) else "", None
        if word == "?" and token.type in (tokenize.OP, tokenize.ERRORTOKEN):
            if tokens[i - 1].string != ")":
                raise CompileError(row, "`?` goes right after a call")
            asks.add(spot(*tokens[i - 1].end))
            new = " "
        if token.type != tokenize.NAME and not new:
            continue
        if word == "def":
            header = row
        if word not in ("mut", "?") and (after.type != tokenize.NAME or keyword.iskeyword(after.string)):
            continue      # `move`, `view`, `error` and so on are ordinary names elsewhere
        if word == "class":
            raise CompileError(row, "write `struct` instead of `class`")
        if word in ("struct", "enum", "error"):
            kinds[row] = word
            new = "class" + " " * (len(word) - 5)
        elif word == "raises":
            if header is None:
                raise CompileError(row, "`raises` goes behind the head of a function")
            last = i + 1
            while tokens[last + 1].string in (",", "."):
                last += 2
            if tokens[last].end[0] != row:
                raise CompileError(row, "write `raises` and its errors on one line")
            raises[header] = tuple("".join(t.string for t in tokens[i + 1:last + 1]).split(","))
            word = line[col:tokens[last].end[1]]
            new = " " * len(word)
        elif word in ("mut", "move", "view"):
            marks[spot(*after.start)] = word
            new = " " * len(word)
        if new:
            lines[row - 1] = line[:col] + new + line[col + len(word):]
    return "".join(lines), marks, asks, raises, kinds


class Module:
    def __init__(self, source, path, python=None):
        self.source, self.path, self.python = source, str(path), python      # python: the name of the module to make for it
        self.files, self.trees = [], []
        self.defined = {}        # file name -> {name at its top level: full name}
        self.marks, self.asks, self.raises, self.kinds = {}, set(), {}, {}
        self.used_marks, self.used_asks, self.imports = set(), set(), set()
        self.structs, self.enums, self.functions, self.constants = {}, {}, {}, {}
        self.errors = {}         # name of an error -> its number in C
        self.fields_of = {}      # struct type -> {field: (type, default, annotation)}
        self.cases_of = {}       # enum type -> {case: [types]}
        self.types = {STR: "str", BYTES: "bytes"}      # every type used that is not a scalar -> its C name
        self.literals = {}       # text in the program -> its C name
        self.tables = []         # C tables that only some programs need
        self.helpers, self.sorts = set(), {}
        self.maps = {}           # dictionary type -> (its line, C functions to hash, compare and write its keys)
        self.prototypes, self.bodies = [], []
        self.jobs = {}           # for each place that starts a task, the C name of its struct -> its C code
        self.problems = None     # for an editor, a list of all errors instead of stopping at the first
        self.exports = []        # functions that Python can call
        self.threads = False     # whether there is a `with tasks()` anywhere
        self.instances, self.queue, self.compiled = {}, [], []
        self.ctype(STRS, None)

        text, marks, _, _, kinds = prepare(LIBRARY)
        self.library = ast.increment_lineno(ast.parse(text), LIBRARY_LINE)
        self.marks |= {(row + LIBRARY_LINE, col): word for (row, col), word in marks.items()}
        self.kinds |= {row + LIBRARY_LINE: kind for row, kind in kinds.items()}

    # --- top level ---

    def problem(self, error):
        if self.problems is None:
            raise error
        self.problems.append(self.placed(error))

    def placed(self, error):
        """The same error, with its file and the line in there, and the names of the main file as they were written."""
        if error.file is None:
            error.args = re.sub(rf"\b{re.escape(MAIN)}", "", str(error)),
            number, error.line = divmod(error.line, FILE_LINES)
            error.file = self.files[number]
        return error

    def compile(self, tests):
        try:
            self.load(self.source, self.path, MAIN, None)
            return self.translate(tests)
        except CompileError as e:
            raise self.placed(e)

    def load(self, source, path, prefix, asked):
        """Read a file, then those it imports, and give all names at the top level their full name, so that files cannot meet."""
        start = len(self.files) * FILE_LINES
        self.files.append(File(path, [line.encode() for line in io.StringIO(source).readlines()], asked))
        try:
            text, marks, asks, raises, kinds = prepare(source)
            tree = ast.increment_lineno(ast.parse(text), start)
        except CompileError as e:
            raise CompileError(start + e.line, str(e))
        except (SyntaxError, tokenize.TokenError) as e:
            line = getattr(e, "lineno", None) or (e.args[1][0] if len(e.args) > 1 else 1)
            raise CompileError(start + line, e.args[0])
        self.marks |= {(row + start, col): word for (row, col), word in marks.items()}
        self.asks |= {(row + start, col) for row, col in asks}
        self.kinds |= {row + start: kind for row, kind in kinds.items()}
        own = self.defined[Path(path).name] = {}
        for node in tree.body:
            if isinstance(node, (ast.FunctionDef, ast.ClassDef)):
                own[node.name] = node.name = prefix + node.name
            elif isinstance(node, ast.Assign) and isinstance(node.targets[0], ast.Name):
                own[node.targets[0].id] = prefix + node.targets[0].id
        names = Names(dict(own))
        for node in tree.body:
            for alias in node.names if isinstance(node, (ast.Import, ast.ImportFrom)) else []:
                self.follow(node, alias, names.names, start)
        names.visit(tree)
        for row, errors in raises.items():
            found = [(ast.Name(name), file) for file, _, name in (error.rpartition(".") for error in errors)]
            found = [ast.Attribute(ast.Name(file), name.id, ast.Load()) if file else name for name, file in found]
            self.raises[row + start] = tuple(ast.unparse(names.visit(ast.copy_location(node, ast.Pass(lineno=row + start, col_offset=0)))) for node in found)
        self.trees.append(tree)      # after those it imports, because a constant can only use earlier ones

    def follow(self, node, alias, names, start):
        """Add what one part of an import brings to the names of a file."""
        whole = isinstance(node, ast.Import)
        file, short = alias.name if whole else node.module or "", alias.asname or alias.name
        if file in MODULES:
            if not whole or alias.asname:
                raise CompileError(node.lineno, f"write `import {file}` and then `{file}.name`", node)
            self.imports.add((start // FILE_LINES, file))
            return
        if not file.isidentifier() or not whole and node.level:
            raise CompileError(node.lineno, "an import names one file in the same folder, without a dot", node)
        path = Path(self.path).parent / f"{file}.tiny"
        if path.name not in self.defined:
            try:
                if path.name not in os.listdir(path.parent):      # exact, also where the disk ignores upper and lower case
                    raise CompileError(node.lineno, f"there is no {path.name} in this folder, and the library only has {', '.join(sorted(MODULES))}", node)
                source = path.read_text(encoding="utf-8")
            except (OSError, UnicodeDecodeError) as e:
                raise CompileError(node.lineno, f"cannot read {path.name}: {e}", node)
            self.load(source, str(path), f"{file}.", node)
        found = self.defined[path.name]
        if not whole and alias.name not in found:
            raise CompileError(node.lineno, f"`{file}` does not define `{alias.name}`", alias)
        full = found if whole else found[alias.name]
        if short in RESERVED or names.setdefault(short, full) != full:
            raise CompileError(node.lineno, f"`{short}` is already defined", alias)

    def segment(self, node):
        """The text of a part of the program."""
        number, first = divmod(node.lineno, FILE_LINES)
        lines = self.files[number].lines[first - 1:node.end_lineno % FILE_LINES]
        lines[-1] = lines[-1][:node.end_col_offset]
        lines[0] = lines[0][node.col_offset:]
        return b"".join(lines).decode()

    def translate(self, tests):
        for node in self.library.body:
            if isinstance(node, ast.FunctionDef):
                node.name = f"heapq.{node.name}"
            self.define(node)
        for tree in self.trees:
            for node in tree.body:
                self.define(node)
        self.check_spans()
        for name, node in {**self.structs, **self.enums}.items():
            if not node.type_params:
                self.ctype((name,), node)
                for method in node.body:
                    if isinstance(method, ast.FunctionDef):
                        self.instance(method, (name,), {}, method.lineno)
        for node in self.functions.values():
            for error in self.raises.get(node.lineno, ()):
                if error not in self.errors and error != "Error":
                    raise CompileError(node.lineno, f"`{error}` is not an error")
            if not node.type_params:
                self.instance(node, None, {}, node.lineno)
        wrappers = []
        for node in self.exports if self.python or self.problems is not None else []:
            try:
                wrappers.append(self.wrapper(node))
            except CompileError as e:
                self.problem(e)
        uncaught = " ".join(f"case {number}: {self.report(name)} break;" for name, number in self.errors.items())
        while self.queue or any(not helpers for _, helpers in self.maps.values()):
            if self.queue:
                function = Function(self, *self.queue.pop(0))
                try:
                    function.compile()
                except CompileError as e:
                    known = ", ".join(f"{k} = {show(v)}" for k, v in function.env.items())
                    here = e.line < LIBRARY_LINE
                    self.problem(CompileError(e.line if here else function.line, f"{e} (in {function.node.name} for {known})" if known else str(e),
                                              e.node if here else None))
                continue
            for t, (line, helpers) in self.maps.items():
                try:
                    if self.owned(t[1]):
                        raise CompileError(line, f"{show(t[1])} cannot be a dictionary key, because it can change")
                    self.maps[t] = line, helpers or [self.helper(what, t[1], line) for what in ("hash", "eq", "show")]
                except CompileError as e:
                    self.problem(e)
                    self.maps[t] = line, ["none"] * 3

        generic = [n for tree in self.trees for n in ast.walk(tree) if isinstance(n, ast.FunctionDef) and n not in self.compiled]
        unused = [(spot, self.marks[spot]) for spot in self.marks.keys() - self.used_marks]
        for (line, _), word in sorted(unused + [(spot, "?") for spot in self.asks - self.used_asks]) if not self.problems else []:
            if line < LIBRARY_LINE and not any(n.lineno <= line <= n.end_lineno for n in generic):
                raise CompileError(line, f"`{word}` has no meaning here")

        calls = ""
        own = [n.removeprefix(MAIN) for n in self.functions if n.startswith(MAIN)]
        tested = [n for n in own if n.startswith("test_")]
        for entry in [n for n in own if n in ("main", *tested)] if self.problems is not None else tested if tests else [] if self.python else ["main"]:
            if entry not in own:
                raise CompileError(1, "there is no main()")
            node, given = self.functions[MAIN + entry], []
            if entry == "main" and [ast.unparse(p.annotation or p) for p in node.args.args] == ["list[str]"]:
                given = ["&args"]
            if node.type_params or len(node.args.args) != len(given) or any(self.marks.get((p.lineno, p.col_offset)) for p in node.args.args):
                self.problem(CompileError(node.lineno, "main() can only take `args: list[str]`" if entry == "main" else f"{entry}() cannot take arguments"))
                continue
            result = self.instance(node, None, {}, node.lineno)
            calls += f"    {result}({', '.join(given + ['&err'] * bool(self.raises_of(node)))});\n    if (err.kind) rt_uncaught({c_string(entry)}, err);\n"
        if tests:
            calls += f'    puts("{len(tested)} tests passed");\n'

        done, layouts = set(), []
        for t in list(self.types):
            layouts += self.layout(t, done)
        flat_types = [c for t, c in self.types.items() if self.inline(t)]
        pointing = [f"typedef struct {{ {self.ctype(t[1], None)} *data; int64_t len, cap; }} {c};" if t[0] == "list" else f"DICT_TYPE({c});" if t[0] == "dict"
                    else f"typedef struct {{ struct {c}$box *box; }} {c};" if t[0] == "Lock" else f"typedef struct {{ rt_job *job; {self.ctype(t[1], None)} *value; }} {c};"
                    for t, c in self.types.items() if t[0] in ("list", "dict", "Lock", "Task") and t != STRS]
        memory = [self.memory(t, c) for t, c in self.types.items() if self.counted(t) and t not in (STR, BYTES, CONN, LISTENER)]
        lists = [f"LIST({c}, {self.ctype(t[1], None)}, {self.cloner(t[1])})" for t, c in self.types.items() if t[0] == "list" and t != STRS]
        locks = [f"LOCK({c}, {self.ctype(t[1], None)})" for t, c in self.types.items() if t[0] == "Lock"]
        dicts = [f"DICT({self.types[t]}, {self.ctype(t[1], None)}, {self.ctype(t[2], None)}, {hashed}, {same}, {self.cloner(t[1])}, "
                 f"{self.cloner(t[1], 'drop')}, {shown})" for t, (_, (hashed, same, shown)) in self.maps.items()]
        return "\n".join([
            f"static const char *const rt_files[] = {{{', '.join(c_string(Path(f.path).name if self.python else f.path) for f in self.files)}}};", "#define TASKS" * self.threads, "#define MODULE" * bool(self.python), Path(__file__).with_name("runtime.h").read_text(), *self.tables,
            *[f"static str {c} = {{(const uint8_t *){c_string(data)}, {len(data)}, NULL}};" for data, c in self.literals.items()],
            *[f"typedef struct {c} {c};" for c in flat_types], *pointing, *layouts,
            *locks, *[head + ";" for heads, _ in memory for head in heads], *self.prototypes, *lists, *dicts,
            *[f"SORT({self.ctype(t, None)}, {compare})" for t, compare in self.sorts.items()],
            *[f"{head} {{ {body} }}" for heads, bodies in memory for head, body in zip(heads, bodies)], *self.jobs.values(), *self.bodies,
            *(self.python_module(wrappers) if self.python else [            "static void rt_uncaught(const char *where, rt_error e) {", "    rt_text o = {0}, *out = &o;",
            f"    switch (e.kind) {{ {uncaught} }}",
            '    fflush(stdout), fprintf(stderr, "%s: ", where), rt_exit(rt_finish(out));', "}",
            "int main(int argc, char **argv) {", "    rt_error err = {0};",
            "    if (getentropy(&rt_seed, sizeof rt_seed)) rt_seed = (uint64_t)&argc;",
            f"    list$str args = rt_arguments(argc, argv);\n{calls}    list$str$drop(&args);\n    return 0;\n}}\n"])])

    def check_spans(self):
        nodes = [node for tree in self.trees for node in ast.walk(tree)]
        allowed = {id(p.annotation) for f in nodes if isinstance(f, ast.FunctionDef)
                   for p in f.args.args if (p.lineno, p.col_offset) not in self.marks}
        for node in nodes:
            if isinstance(node, ast.Subscript) and ast.unparse(node.value) == "Span" and id(node) not in allowed:
                raise CompileError(node.lineno, "a Span is a read-only view, so it can only be the type of an argument, without a mark")

    # --- modules for Python ---

    def wrapper(self, node):
        """C that calls an exported function with values from Python."""
        name, marks, params = plain(node.name), self.marks, node.args.args
        words = [marks.get((p.lineno, p.col_offset)) for p in params]
        if node.type_params or "mut" in words or node.returns and marks.get((node.returns.lineno, node.returns.col_offset)) == "view":
            raise CompileError(node.lineno, "an exported function cannot have type parameters" if node.type_params else
                               "an exported function cannot change the values of Python, so return the new ones" if "mut" in words else
                               "an exported function cannot return a view, so return a copy")
        for p in params:
            if p.annotation is None:
                raise CompileError(p.lineno, f"`{p.arg}` needs a type")
        types = [self.resolve(p.annotation, {}) for p in params]
        returns = self.resolve(node.returns, {}) if node.returns else NONE
        fields, given, reads, frees = [], [], [], []
        for i, (p, word, t) in enumerate(zip(params, words, types)):
            c, borrow = self.ctype(t, None), numbers(t) and word != "move"
            fields.append(f"{c} a{i};")
            given.append(f"s->a{i}" if not self.counted(t) else f"{c}$take(&s->a{i})" if word == "move" else f"&s->a{i}")
            keep = f", {f'&keep[{i}]' if borrow else 'NULL'}" if numbers(t) else ""
            reads.append(f"    if (!{self.helper('unpack', t, p.lineno)}(o[{i}], &s.a{i}{keep})) rt_blame({c_string(p.arg)}); else")
            if self.counted(t):
                frees.append(f"    {f'if (keep[{i}].obj) PyBuffer_Release(&keep[{i}]); else ' if borrow else ''}{c}$drop(&s.a{i});")
        given += ["&s->err"] * bool(self.raises_of(node))
        call, done = f"{self.instance(node, None, {}, node.lineno)}({', '.join(given)});", "out = Py_NewRef(Py_None);"
        if returns != NONE:
            c = self.ctype(returns, None)
            fields.append(f"{c} out;")
            call, done = f"s->out = {call}", f"out = {self.helper('pack', returns, node.lineno)}(s.out);{f' {c}$drop(&s.out);' * self.counted(returns)}"
        return "\n".join([
            f"struct py${name} {{ {' '.join(fields)} rt_error err; }};",
            f"static void py${name}$run(void *call) {{ struct py${name} *s = call; {call} }}",
            f"static PyObject *py${name}(PyObject *self, PyObject *args, PyObject *named) {{",
            f"    static char *names[] = {{{''.join(c_string(p.arg) + ', ' for p in params)}NULL}};",
            f"    PyObject *o[{len(params) + 1}], *out = NULL;", f"    Py_buffer keep[{len(params) + 1}] = {{0}};", f"    struct py${name} s = {{0}};",
            f"    if (!PyArg_ParseTupleAndKeywords(args, named, {c_string('O' * len(params) + ':' + name)}, names{''.join(f', &o[{i}]' for i in range(len(params)))})) return NULL;",
            *reads, f"    if (rt_guard(py${name}$run, &s)) {{ if (s.err.kind) rt_uncaught(NULL, s.err); else {{ {done} }} }}", *frees, "    return out;", "}"])

    def python_module(self, wrappers):
        if not wrappers:
            raise CompileError(1, "no function here is marked with @export")
        classes = {name: f"{self.types[(name,)]}$class" for name in self.errors if name not in ("ValueError", "IoError")}
        for name in classes:
            if sum(plain(name) == plain(other) for other in classes) > 1:
                raise CompileError(self.structs[name].lineno, f"two errors are called {plain(name)}, but Python needs one name for each")
        cases = [f"    case {number}: type = {classes.get(name, 'PyExc_OSError' if name == 'IoError' else 'PyExc_ValueError')}; "
                 f"{self.helper('show', (name,), 1)}(out, *({c} *)e.value); {self.cloner((name,), 'drop')}(({c} *)e.value); break;"
                 for name, number in self.errors.items() for c in [self.types[(name,)]]]
        methods = [f"        {{{c_string(plain(f.name))}, (PyCFunction)(void (*)(void))py${plain(f.name)}, METH_VARARGS | METH_KEYWORDS, "
                   + c_string(f"{plain(f.name)}({', '.join(p.arg for p in f.args.args)})\n--\n\n{ast.get_docstring(f) or ''}") + "}," for f in self.exports]
        return [
            *[f"static PyObject *{c};" for c in classes.values()],
            "static void rt_uncaught(const char *where, rt_error e) {      // becomes a Python error", "    rt_text o = {0}, *out = &o;",
            "    PyObject *type = NULL;", "    switch (e.kind) {", *cases, "    }", "    str text = rt_finish(out);", "    PyObject *message = str$pack(text);",
            "    if (message) PyErr_SetObject(type, message), Py_DECREF(message);", "    str$drop(&text), free(e.value);", "}", *wrappers,
            f"PyMODINIT_FUNC PyInit_{self.python}(void) {{", "    static PyMethodDef functions[] = {", *methods, "        {0}", "    };",
            f"    static struct PyModuleDef module = {{PyModuleDef_HEAD_INIT, {c_string(self.python)}, {c_string(ast.get_docstring(self.trees[-1]) or '')}, -1, functions}};",
            "    if (getentropy(&rt_seed, sizeof rt_seed)) rt_seed = (uint64_t)&module;",
            "    PyObject *arrays = PyImport_ImportModule(\"array\"), *m;",
            "    if (!arrays || !(rt_array_type = PyObject_GetAttrString(arrays, \"array\")) || !(rt_frombytes = PyUnicode_InternFromString(\"frombytes\"))) return NULL;",
            "    Py_DECREF(arrays), m = PyModule_Create(&module);",
            *[f"    if (m && (!({c} = PyErr_NewException({c_string(f'{self.python}.{plain(name)}')}, NULL, NULL)) || PyModule_AddObjectRef(m, {c_string(plain(name))}, {c}))) Py_CLEAR(m);"
              for name, c in classes.items()], "    return m;", "}\n"]

    def report(self, name):
        """C that writes an error nobody caught."""
        value = f"*({self.types[(name,)]} *)e.value"
        title = f"rt_put_c(out, {c_string(name + ': ')}); " if name in ("ValueError", "IoError") else ""
        return f"{title}{self.helper('show', (name,), 1)}(out, {value});"

    def define(self, node):
        if isinstance(node, (ast.Import, ast.ImportFrom)):
            return
        if isinstance(node, ast.Expr) and isinstance(node.value, ast.Constant) and isinstance(node.value.value, str):
            return
        if isinstance(node, (ast.FunctionDef, ast.ClassDef)):
            kind = self.kinds.get(node.lineno)
            name, table = node.name, self.functions if isinstance(node, ast.FunctionDef) else self.enums if kind == "enum" else self.structs
            for part in [node] + (node.body if table is not self.functions else []):
                if isinstance(part, ast.FunctionDef):
                    a = part.args
                    if part is node and [ast.unparse(d) for d in part.decorator_list] == ["export"]:
                        self.exports += [part] * (part.lineno < FILE_LINES)      # only those of the main file
                    elif part.decorator_list:
                        raise CompileError(part.lineno, "the only decorator is `@export`, for functions at the top level")
                    if a.vararg or a.kwarg or a.kwonlyargs or a.posonlyargs or a.defaults:
                        raise CompileError(part.lineno, "defaults and * arguments are not supported yet")
            if table is not self.functions and (node.bases or node.keywords or node.decorator_list):
                raise CompileError(node.lineno, f"{'an' if kind[0] == 'e' else 'a'} {kind} cannot inherit or be decorated")
            if kind in ("enum", "error") and node.type_params:
                raise CompileError(node.lineno, f"an {kind} with type parameters is not supported yet")
            if kind == "error":
                self.errors[name] = len(self.errors) + 1
            value = node
        elif isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name):
            name, table, value = node.targets[0].id, self.constants, node.value
            for part in ast.walk(value):
                if isinstance(part, ast.Call) or isinstance(part, ast.Name) and part.id not in (*self.constants, "math"):
                    raise CompileError(node.lineno, "a constant can only use numbers, text, math.pi and earlier constants")
        else:
            raise CompileError(node.lineno, "only imports, constants, structs, enums, errors and functions can be at the top level")
        if self.known(name) or node.lineno < LIBRARY_LINE and plain(name) in RESERVED:
            raise CompileError(node.lineno, f"`{name}` is already defined")
        table[name] = value

    def known(self, name):
        return name in self.structs or name in self.enums or name in self.functions or name in self.constants

    def raises_of(self, node):
        """The errors a function can raise. Tests may raise anything."""
        return self.raises.get(node.lineno) or (("Error",) if plain(node.name).startswith("test_") else ())

    # --- types ---

    def resolve(self, node, env):
        """The type an annotation stands for. `env` holds the types of T, K and so on."""
        unknown = CompileError(node.lineno, f"`{ast.unparse(node)}` is not a type this compiler knows")
        if isinstance(node, ast.Constant) and node.value is None:
            return NONE
        if isinstance(node, ast.BinOp) and isinstance(node.op, ast.BitOr):
            sides = [t for t in (self.resolve(node.left, env), self.resolve(node.right, env)) if t != NONE]
            if len(sides) != 1 or sides[0][0] == "?":
                raise CompileError(node.lineno, "a type can only be joined with None, use an enum for other choices")
            t = ("?", sides[0])
        elif isinstance(node, ast.Name):
            if node.id in env:
                if env[node.id] is None:
                    raise CompileError(node.lineno, f"cannot tell what {node.id} is here, write the full type")
                return env[node.id]
            t = (node.id,)
        elif isinstance(node, ast.Subscript) and isinstance(node.value, ast.Name):
            args = node.slice.elts if isinstance(node.slice, ast.Tuple) else [node.slice]
            t = (node.value.id, *[self.resolve(arg, env) for arg in args])
            if t[0] == "Span":      # to a function that only reads it, a list is the same thing
                if len(t) != 2 or t[1] not in CODES:
                    raise CompileError(node.lineno, "a Span holds one type of number, as in `Span[f64]`")
                t = ("list", t[1])
        elif isinstance(node, ast.Attribute) and (node.lineno // FILE_LINES, "net") in self.imports and ast.unparse(node) in SINGLE:
            t = (ast.unparse(node),)
        else:
            raise unknown
        if t in SCALARS and t != NONE:
            return t
        wanted = {"list": 1, "dict": 2, "tuple": max(1, len(t) - 1), "?": 1, "str": 0, "bytes": 0, "Lock": 1,
                  "Task": max(1, len(t) - 1), "net.Conn": 0, "net.Listener": 0}.get(t[0])
        if t[0] in self.structs or t[0] in self.enums:
            wanted = len((self.structs.get(t[0]) or self.enums[t[0]]).type_params)
        if wanted != len(t) - 1 or NONE in t[2 if t[0] == "Task" else 1:]:
            raise unknown
        if t[0] == "Task" and any(part[0] not in self.errors for part in t[2:]):
            raise CompileError(node.lineno, "after the result, a Task only lists errors, as in `Task[i64, IoError]`")
        self.ctype(t, node)
        return t

    def unify(self, node, t, env):
        """Learn T, K and so on by comparing an annotation with an actual type."""
        if isinstance(node, ast.Name) and node.id in env:
            env[node.id] = env[node.id] or t
        elif isinstance(node, ast.BinOp):
            for side in (node.left, node.right):
                self.unify(side, t[1] if t[0] == "?" else t, env)
        elif isinstance(node, ast.Subscript) and isinstance(node.value, ast.Name) and {"Span": "list"}.get(node.value.id, node.value.id) == t[0]:
            args = node.slice.elts if isinstance(node.slice, ast.Tuple) else [node.slice]
            for arg, part in zip(args, t[1:]):
                self.unify(arg, part, env)

    def ctype(self, t, node):
        if t in SCALARS:
            return SCALARS[t]
        if t not in self.types:
            self.types[t] = "$".join(flat(t))
            for part in t[1:]:
                self.ctype(part, node)
            if t[0] in self.structs or t[0] in self.enums:
                try:
                    (self.study_struct if t[0] in self.structs else self.study_enum)(t)
                except CompileError:
                    del self.types[t]      # so that every use of it gives the same error
                    raise
            elif t[0] == "dict":
                self.maps[t] = node.lineno, None
        return self.types[t]

    def study_struct(self, t):
        fields, env = {}, self.struct_env(t)
        for part in self.structs[t[0]].body:
            if isinstance(part, ast.AnnAssign) and isinstance(part.target, ast.Name):
                for name_node in ast.walk(part.value) if part.value else []:
                    if isinstance(name_node, ast.Name) and not (self.known(name_node.id) or name_node.id == "math"):
                        raise CompileError(part.lineno, "a default can only use constants")
                fields[part.target.id] = (self.resolve(part.annotation, env), part.value, part.annotation)
            elif not (isinstance(part, (ast.FunctionDef, ast.Pass)) or isinstance(part, ast.Expr)):
                raise CompileError(part.lineno, "a struct holds only `name: type` fields and functions")
        self.fields_of[t] = fields
        for field, default, annotation in fields.values():
            self.finite(t, field, annotation)
            if t[0] in self.errors and self.contains(field, SINGLE):
                raise CompileError(annotation.lineno, f"an error cannot hold a {show(field)}")

    def study_enum(self, t):
        cases = {}
        for part in self.enums[t[0]].body:
            case = part.value if isinstance(part, ast.Expr) else None
            if isinstance(case, ast.Constant) and isinstance(case.value, str):
                continue
            name = case.func if isinstance(case, ast.Call) and case.args and not case.keywords else case
            if not isinstance(name, ast.Name) or name.id in cases:
                raise CompileError(part.lineno, "an enum holds only its cases, such as `Name` or `Name(type)`, each once")
            cases[name.id] = [self.resolve(arg, {}) for arg in case.args] if name is not case else []
        self.cases_of[t] = cases
        for part in self.enums[t[0]].body:
            for arg in part.value.args if isinstance(part.value, ast.Call) else []:
                self.finite(t, self.resolve(arg, {}), arg)

    def finite(self, t, part, node):
        """Refuse a type that would have to contain itself."""
        seen, todo = set(), [part]
        while todo:
            part = todo.pop()
            if part == t:
                raise CompileError(node.lineno, f"{show(t)} cannot contain itself, use a list")
            if part not in seen:
                seen.add(part)
                todo += [inner for _, _, inner in self.members(part)]

    def struct_env(self, t):
        return dict(zip([p.name for p in self.structs[t[0]].type_params], t[1:]))

    def inline(self, t):
        """Whether C stores a value of this type as a struct of our own."""
        return t[0] in ("?", "tuple") or t[0] in self.structs or t[0] in self.enums

    def members(self, t):
        """What is stored directly inside: (C test for it being there, C name, type). `$` stands for the value."""
        if t[0] == "?":
            return [("$some", "v", t[1])]
        if t[0] == "tuple":
            return [("", f"f{i}_", part) for i, part in enumerate(t[1:])]
        if t in self.cases_of:
            return [(f"$tag == {tag}", f"u.{case}_.f{i}_", part)
                    for tag, (case, parts) in enumerate(self.cases_of[t].items(), 1) for i, part in enumerate(parts)]
        return [("", f"{name}_", field[0]) for name, field in self.fields_of.get(t, {}).items()]

    def layout(self, t, done):
        """The C definition of a struct, after those of everything stored inside it."""
        if t in done or not self.inline(t):
            return []
        done.add(t)
        before = [line for _, _, part in self.members(t) for line in self.layout(part, done)]
        if t in self.cases_of:      # tag 0 is a value that was moved away or never set
            cases = [f"struct {{ {' '.join(f'{self.ctype(p, None)} f{i}_;' for i, p in enumerate(parts))} }} {case}_;"
                     for case, parts in self.cases_of[t].items() if parts]
            body = f"int tag; union {{ {' '.join(cases)} }} u;" if cases else "int tag;"
        else:
            body = "bool some; " * (t[0] == "?") + " ".join(f"{self.ctype(part, None)} {name};" for _, name, part in self.members(t))
        return [*before, f"struct {self.types[t]} {{ {body} }};"]

    def counted(self, t):
        """Whether a value of this type holds memory that must be freed."""
        return t[0] in ("str", "bytes", "list", "dict", *SINGLE) or any(self.counted(part) for _, _, part in self.members(t))

    def owned(self, t):
        """Whether it has one owner, and so moves instead of copying by itself."""
        return t[0] in ("list", "dict", *SINGLE) or any(self.owned(part) for _, _, part in self.members(t))

    def contains(self, t, kinds):
        """Whether one of these kinds of type is anywhere inside."""
        seen, todo = set(), [t]
        while todo:
            part = todo.pop()
            if part[0] in kinds:
                return True
            if part not in seen:
                seen.add(part)
                todo += [*part[1:], *[inner for _, _, inner in self.members(part)]]
        return False

    def cloner(self, t, what="clone"):
        return f"{self.ctype(t, None)}${what}" if self.counted(t) else {"clone": "rt_same", "drop": "rt_keep"}[what]

    def memory(self, t, c):
        """C functions that free, copy, replace and move a value that holds memory: their heads and bodies."""
        heads = (f"static void {c}$drop({c} *v)", f"static {c} {c}$clone(const {c} *v)",
                 f"static {c} *{c}$set({c} *p, {c} v)", f"static {c} {c}$take({c} *p)")
        if t[0] == "list":
            each = "for (int64_t i = 0; i < v->len; i++)"
            drop = f"{each} {self.cloner(t[1], 'drop')}(&v->data[i]); free(v->data); *v = ({c}){{0}};"
            clone = f"{c} r = {c}$new(v->len); {each} r.data[i] = {self.cloner(t[1])}(&v->data[i]); return r;"
            if not self.counted(t[1]):
                drop, clone = f"free(v->data); *v = ({c}){{0}};", f"return {c}$from(v->data, v->len);"
        elif t[0] == "dict":
            each = f"for (int64_t i = {c}$next(v, 0); i < v->used; i = {c}$next(v, i + 1))"
            drop = (f"{each} {{ {self.cloner(t[1], 'drop')}(&v->entries[i].key); {self.cloner(t[2], 'drop')}(&v->entries[i].value); }} "
                    f"free(v->entries); free(v->index); *v = ({c}){{0}};")
            clone = (f"{c} r = {{0}}; {each} {{ {self.ctype(t[2], None)} *p = {c}$put(&r, v->entries[i].key); "
                     f"*p = {self.cloner(t[2])}(&v->entries[i].value); }} return r;")
        elif t[0] in SINGLE:
            clone = "__builtin_trap();"      # the compiler refuses to copy these
            drop = (f"if (v->job) rt_unref(v->job); *v = ({c}){{0}};" if t[0] == "Task" else
                    f"if (v->box) {self.cloner(t[1], 'drop')}(&v->box->value), pthread_mutex_destroy(&v->box->m), free(v->box); *v = ({c}){{0}};")
        else:
            parts = [(f"if ({test.replace('$', 'v->')}) " if test else "", name, self.ctype(part, None))
                     for test, name, part in self.members(t) if self.counted(part)]
            drop = " ".join(f"{test}{part}$drop(&v->{name});" for test, name, part in parts)
            drop += " v->tag = 0;" if t in self.cases_of else " v->some = false;" if t[0] == "?" else ""
            clone = f"{c} r = *v; " + " ".join(f"{test}r.{n} = {part}$clone(&v->{n});" for test, n, part in parts) + " return r;"
        return heads, (drop, clone, f"{c}$drop(p); *p = v; return p;", f"{c} v = *p; *p = ({c}){{0}}; return v;")

    def holds(self, outer, inner, seen=()):
        """Whether a value of type `inner` can be found somewhere inside `outer`."""
        if outer == inner:
            return True
        if outer in SCALARS or outer in seen:
            return False
        parts = outer[1:] if outer[0] in ("list", "dict", "Task") else [part for _, _, part in self.members(outer)]
        return any(self.holds(part, inner, (*seen, outer)) for part in parts)

    # --- comparing, hashing and writing values ---

    def helper(self, what, t, line):
        """The C function that does `what` with values of this type: eq, cmp, has, hash, show, pack or unpack."""
        c = self.ctype(t, None)
        name = f"{c}${what}"
        if what in ("pack", "unpack") and (t[0] in SINGLE or t[0] in self.structs or t[0] in self.enums):
            raise CompileError(line, f"a {show(t)} cannot be exchanged with Python yet, use numbers, text, lists, dictionaries and tuples")
        if t[0] in SINGLE:
            raise CompileError(line, f"a {show(t)} cannot be {'printed' if what == 'show' else 'compared'}")
        if t in SCALARS or t in (STR, BYTES):
            if what == "hash" and t == F64:
                raise CompileError(line, "an f64 cannot be a dictionary key, because rounding makes equal keys rare")
            return name
        if name in self.helpers:
            return name
        self.helpers.add(name)
        head, body = {
            "eq": (f"static bool {name}({c} a, {c} b)", self.write_eq),
            "cmp": (f"static int {name}({c} a, {c} b)", self.write_cmp),
            "hash": (f"static uint64_t {name}({c} a)", self.write_hash),
            "show": (f"static void {name}(rt_text *out, {c} a)", self.write_show),
            "has": (f"static bool {name}({c} a, {self.ctype(t[1], None) if t[1:] else c} b)", self.write_has),
            "pack": (f"static PyObject *{name}({c} a)", self.write_pack),
            "unpack": (f"static bool {name}(PyObject *o, {c} *out{', Py_buffer *keep' * numbers(t)})", self.write_unpack)}[what]
        self.prototypes.append(head + ";")
        self.bodies.append(f"{head} {{ {body(t, c, line)} }}")
        return name

    def own_method(self, t, name):
        """C that calls a comparison which the struct defines itself."""
        method = self.method(t, name)
        if method is None:
            return None
        params, env = method.args.args, self.struct_env(t)
        plain = len(params) == 2 and params[1].annotation and method.returns and not self.raises_of(method)
        if not plain or self.resolve(params[1].annotation, env) != t or self.resolve(method.returns, env) != BOOL:
            raise CompileError(method.lineno, f"this must be `def {name}(self, other: {show(t)}) -> bool`")
        at = "&" * self.counted(t)
        return lambda a, b: f"{self.instance(method, t, env, method.lineno)}({at}{a}, {at}{b})"

    def write_eq(self, t, c, line):
        if t[0] == "list":
            same = self.helper("eq", t[1], line)
            return (f"if (a.len != b.len) return false; for (int64_t i = 0; i < a.len; i++) "
                    f"if (!{same}(a.data[i], b.data[i])) return false; return true;")
        if t[0] == "dict":
            return (f"if (a.len != b.len) return false; for (int64_t i = {c}$next(&a, 0); i < a.used; i = {c}$next(&a, i + 1)) {{ "
                    f"{self.ctype(t[2], None)} *p = {c}$find(&b, a.entries[i].key); "
                    f"if (!p || !{self.helper('eq', t[2], line)}(a.entries[i].value, *p)) return false; }} return true;")
        own = self.own_method(t, "__eq__")
        if own:
            return f"return {own('a', 'b')};"
        tests = ["a.some == b.some"] * (t[0] == "?") + ["a.tag == b.tag"] * (t in self.cases_of)
        for test, name, part in self.members(t):
            same = f"{self.helper('eq', part, line)}(a.{name}, b.{name})"
            tests.append(f"(!({test.replace('$', 'a.')}) || {same})" if test else same)
        return f"return {' && '.join(tests) or 'true'};"

    def write_cmp(self, t, c, line):
        if t[0] == "list":
            return (f"for (int64_t i = 0; i < a.len && i < b.len; i++) {{ int c = {self.helper('cmp', t[1], line)}(a.data[i], b.data[i]); "
                    "if (c) return c; } return (a.len > b.len) - (a.len < b.len);")
        if t[0] == "tuple":
            each = [f"c = {self.helper('cmp', part, line)}(a.{name}, b.{name}); if (c) return c;" for _, name, part in self.members(t)]
            return f"int c; {' '.join(each)} return 0;"
        own = self.own_method(t, "__lt__")
        if not own:
            raise CompileError(line, f"{show(t)} has no order" + (", give it a function `__lt__`" if t[0] in self.structs else ""))
        return f"return {own('a', 'b')} ? -1 : {own('b', 'a')} ? 1 : 0;"

    def write_hash(self, t, c, line):
        if t[0] in ("list", "dict") or self.method(t, "__eq__"):
            raise CompileError(line, f"{show(t)} cannot be a dictionary key")
        start = "a.tag" if t in self.cases_of else "a.some" if t[0] == "?" else "0"
        return f"uint64_t h = {start}; " + " ".join(
            (f"if ({test.replace('$', 'a.')}) " if test else "") + f"h = rt_mix(h ^ {self.helper('hash', part, line)}(a.{name}), RT_ODD);"
            for test, name, part in self.members(t)) + " return h;"

    def write_has(self, t, c, line):
        return f"for (int64_t i = 0; i < a.len; i++) if ({self.helper('eq', t[1], line)}(a.data[i], b)) return true; return false;"

    def write_show(self, t, c, line):
        put = lambda text: f"rt_put_c(out, {c_string(text)});"
        write = lambda part, value: f"{self.helper('show', part, line)}(out, {value});"
        if t[0] == "list":
            return f"{put('[')} for (int64_t i = 0; i < a.len; i++) {{ if (i) {put(', ')} {write(t[1], 'a.data[i]')} }} {put(']')}"
        if t[0] == "dict":
            return (f"int n = 0; {put('{')} for (int64_t i = {c}$next(&a, 0); i < a.used; i = {c}$next(&a, i + 1)) {{ if (n++) {put(', ')} "
                    f"{write(t[1], 'a.entries[i].key')} {put(': ')} {write(t[2], 'a.entries[i].value')} }} {put('}')}")
        if t[0] == "?":
            return f"if (!a.some) {put('None')} else {write(t[1], 'a.v')}"
        if t in self.cases_of:
            lines = []
            for tag, (case, parts) in enumerate(self.cases_of[t].items(), 1):
                inner = f" {put(', ')} ".join(write(part, f"a.u.{case}_.f{i}_") for i, part in enumerate(parts))
                lines.append(f"case {tag}: {put(f'{plain(t[0])}.{case}' + '(' * bool(parts))} {inner} {put(')') if parts else ''} break;")
            return f"switch (a.tag) {{ {' '.join(lines)} }}"
        if t in (("ValueError",), ("IoError",)):
            return "rt_put(out, a.message_);"
        parts = [(name[:-1] + "=" if t[0] != "tuple" else "", name, part) for _, name, part in self.members(t)]
        inner = f" {put(', ')} ".join(f"{put(label) if label else ''} {write(part, f'a.{name}')}" for label, name, part in parts)
        return f"{put('(' if t[0] == 'tuple' else plain(t[0]) + '(')} {inner} {put(',)' if t[0] == 'tuple' and len(parts) == 1 else ')')}"

    def write_pack(self, t, c, line):
        pack = lambda part, value: f"{self.helper('pack', part, line)}({value})"
        if t[0] == "?":
            return f"return a.some ? {pack(t[1], 'a.v')} : Py_NewRef(Py_None);"
        if t[0] == "dict":
            return (f"PyObject *out = PyDict_New(); for (int64_t i = {c}$next(&a, 0); out && i < a.used; i = {c}$next(&a, i + 1)) {{ "
                    f"PyObject *key = {pack(t[1], 'a.entries[i].key')}, *value = key ? {pack(t[2], 'a.entries[i].value')} : NULL; "
                    "if (!value || PyDict_SetItem(out, key, value)) Py_CLEAR(out); Py_XDECREF(key); Py_XDECREF(value); } return out;")
        if numbers(t):
            return f"return rt_block_of({c_string(CODES[t[1]][0])}, a.data, a.len * (int64_t)sizeof *a.data);"
        put = lambda kind, i, part, value: f"{{ PyObject *item = {pack(part, value)}; if (item) Py{kind}_SET_ITEM(out, {i}, item); else Py_CLEAR(out); }}"
        if t[0] == "list":
            return f"PyObject *out = PyList_New(a.len); for (int64_t i = 0; out && i < a.len; i++) {put('List', 'i', t[1], 'a.data[i]')} return out;"
        return (f"PyObject *out = PyTuple_New({len(t) - 1}); "
                + " ".join(f"if (out) {put('Tuple', i, part, f'a.{name}')}" for i, (_, name, part) in enumerate(self.members(t))) + " return out;")

    def write_unpack(self, t, c, line):
        """Reading a value can run Python code, which can change the list it is in. So hold each item, and look at the length again."""
        read = lambda part, o, out: f"{self.helper('unpack', part, line)}({o}, {out}{', NULL' * numbers(part)})"
        if t[0] == "?":
            return f"if (o == Py_None) return true; out->some = true; return {read(t[1], 'o', '&out->v')};"
        if t[0] == "tuple":
            size = len(t) - 1
            parts = " && ".join(read(part, f"PyTuple_GET_ITEM(o, {i})", f"&out->{name}") for i, (_, name, part) in enumerate(self.members(t)))
            return f'if (!PyTuple_Check(o) || PyTuple_GET_SIZE(o) != {size}) return rt_wrong(o, "a tuple of length {size}"); return {parts};'
        if t[0] == "dict":
            (key, drop_key), (value, drop_value) = [(self.ctype(part, None), self.cloner(part, "drop")) for part in t[1:]]
            return (f'if (!PyDict_Check(o)) return rt_wrong(o, "a dict"); PyObject *items = PyDict_Items(o); bool ok = items; '
                    f"for (Py_ssize_t i = 0; ok && i < PyList_GET_SIZE(items); i++) {{ PyObject *pair = PyList_GET_ITEM(items, i); {key} key = {{0}}; {value} value = {{0}}; "
                    f"ok = {read(t[1], 'PyTuple_GET_ITEM(pair, 0)', '&key')} && {read(t[2], 'PyTuple_GET_ITEM(pair, 1)', '&value')}; "
                    f"if (ok) {{ {value} *place = {c}$put(out, key); {drop_value}(place); *place = value; }} else {drop_value}(&value); {drop_key}(&key); }} "
                    "Py_XDECREF(items); return ok;")
        item, wanted = self.ctype(t[1], None), f"a list, a tuple or an array of {show(t[1])}" if numbers(t) else "a list or a tuple"
        array = (f"if (PyObject_CheckBuffer(o)) {{ rt_numbers n = {{0}}; bool ok = rt_array(o, {c_string(CODES[t[1]])}, {c_string(f"{show(t[1])}, {NUMPY[t[1]]} in NumPy")}, sizeof({item}), keep, &n); "
                 f"*out = ({c}){{n.data, n.len, n.cap}}; return ok; }} " if numbers(t) else "")
        return (f"{array}if (!PyList_Check(o) && !PyTuple_Check(o)) return rt_wrong(o, {c_string(wanted)}); "
                f"for (Py_ssize_t i = 0; i < PySequence_Fast_GET_SIZE(o); i++) {{ PyObject *from = Py_NewRef(PySequence_Fast_GET_ITEM(o, i)); {item} item = {{0}}; "
                f"bool ok = {read(t[1], 'from', '&item')}; Py_DECREF(from); {c}$append(out, item); if (!ok) return false; }} return true;")

    def sorter(self, t, line):
        self.sorts[t] = self.helper("cmp", t, line)
        return f"{self.ctype(t, None)}$order"

    def literal(self, data):
        return self.literals.setdefault(data, f"s${len(self.literals)}")

    # --- functions ---

    def instance(self, node, owner, env, line):
        """The C name of a function for these exact types. Queues it for compiling the first time."""
        key = (node, owner, tuple(env.items()))
        if key not in self.instances:
            own = [part for p in node.type_params for part in flat(env[p.name])]
            self.instances[key] = "$".join((flat(owner) if owner else []) + [node.name.replace(".", "$") + "_"] + own)
            self.queue.append((node, owner, env, self.instances[key], line))
        return self.instances[key]

    def method(self, t, name):
        for part in self.structs[t[0]].body if t[0] in self.structs else []:
            if isinstance(part, ast.FunctionDef) and part.name == name:
                return part


class Function:
    """Compiles one function for one set of types."""

    def __init__(self, module, node, owner, env, cname, line):
        self.module, self.node, self.owner, self.env, self.cname, self.line = module, node, owner, env, cname, line
        self.vars = {}      # name -> Value
        self.live = set()   # names that surely have a value here; None where the code cannot be reached
        self.views = {}     # name of a view that is live -> the paths it may point at here
        self.present = set()     # names of `T | None` variables that are surely not None here
        self.lost = {}      # name -> (line, text before, text after): how it stopped having a value
        self.own = set()         # variables that own their value, so it can be moved out of them
        self.named = set()       # variables that are views, so assigning points them somewhere else
        self.borrowed = set()    # arguments passed as pointers, which outlive this function
        self.locals = []    # (C name, type, "own", "view", "bits" or "argument"); own and argument are freed at the end
        self.temps = {}     # what a hidden variable is for -> its number
        self.held = []      # storage a loop or statement is reading, so nothing may move it
        self.lent = set()   # (group, path) of all that a running task may be reading
        self.groups = {}    # name of an open task group -> its number
        self.scopes = []    # for each open `with`: (its number, the name of its locked value or None)
        self.closers = {}   # number of a `with` -> (C declaration, C code that ends it, which may run more than once)
        self.opened = []    # the C code that ends it, for each `with` compiled so far
        self.events = []    # (path, whether it was moved away) for each change so far, in order
        self.loops = []     # for each open loop, the states at its `continue`s and at its `break`s, and how many `with`s are around it
        self.tries = []     # for each open `try`: (its number, {error: the states where it can be raised}, how many `with`s are around it)
        self.risks = 0      # how many calls that can raise were compiled so far
        self.allowed = module.raises_of(node)
        self.out, self.count = [], 0

    def fail(self, node, message):
        raise CompileError(node.lineno, message, node)

    def line_of(self, node):
        """The line to blame. For code of the library, that is the line which uses it."""
        return node.lineno if node.lineno < LIBRARY_LINE else self.line

    def emit(self, text):
        self.out.append("    " + text)

    def fresh(self):
        self.count += 1
        return self.count

    def ctype(self, t):
        return self.module.ctype(t, self.node)

    def marked(self, node):
        key = (node.lineno, node.col_offset)
        if key in self.module.marks:
            self.module.used_marks.add(key)
        return self.module.marks.get(key)

    def state(self):
        if self.live is None:
            return None
        return frozenset(self.live), {n: p for n, p in self.views.items() if n in self.live}, frozenset(self.present), frozenset(self.lent)

    def restore(self, state):
        self.live, self.views, self.present, self.lent = (None, {}, set(), set()) if state is None else (
            set(state[0]), dict(state[1]), set(state[2]), set(state[3]))

    def peek(self, node, want=None):
        """The type of an expression that will be compiled again, so its effects do not count yet."""
        state, count, risks = self.state(), len(self.events), self.risks
        t = self.expr(node, want).t
        self.restore(state)
        self.risks = risks
        del self.events[count:]
        return t

    def compile(self):
        node, module = self.node, self.module
        module.compiled.append(node)
        params = []
        for i, p in enumerate(node.args.args):
            if self.owner and i == 0:
                t = self.owner
            elif p.annotation is None:
                self.fail(p, f"`{p.arg}` needs a type")
            else:
                t = module.resolve(p.annotation, self.env)
            word, c = self.marked(p), f"{p.arg}_"
            if word == "view" or word == "move" and self.owner and i == 0:
                self.fail(p, "arguments are already views, drop `view`" if word == "view" else "`move self` is not supported yet")
            pointer = word == "mut" or word != "move" and module.counted(t)
            # restrict is sound because a call may not pass storage as `mut` and also pass it a second time.
            params.append(f"{self.ctype(t)} {'*restrict ' if pointer else ''}{c}")
            self.vars[p.arg] = Value(f"(*{c})" if pointer else c, t, ((p.arg,),), word is not None, p.arg)
            self.live.add(p.arg)
            if pointer:
                self.borrowed.add(p.arg)
            elif word == "move":
                self.own.add(p.arg)
                self.locals.append((c, t, "argument"))
        self.returns = module.resolve(node.returns, self.env) if node.returns else NONE
        self.view = bool(node.returns) and self.marked(node.returns) == "view"
        result = f"{self.ctype(self.pointee(self.returns))} *" if self.view else self.ctype(self.returns)
        if self.allowed:
            params.append("rt_error *raised")
        head = f"static {result} {self.cname}({', '.join(params) or 'void'})"
        module.prototypes.append(head + ";")
        self.block(node.body)
        if self.returns != NONE and self.live is not None:
            self.fail(node, f"{node.name} can end without returning a {show(self.returns)}")
        declared = ["    rt_error err = {0};"]
        declared += [f"    {self.ctype(t)} {'*' if how == 'view' else ''}{c} = {{0}};" for c, t, how in self.locals if how != "argument"]
        drops = [f"    {self.ctype(t)}$drop(&{c});" for c, t, how in self.locals if how in ("own", "argument") and module.counted(t)]
        declared += [f"    {declaration}" for declaration, _ in self.closers.values()]
        drops = [f"    {close}" for _, close in reversed(self.closers.values())] + drops      # tasks may still read what is dropped
        if self.allowed:
            self.emit("goto done;")
            self.out.append("failed:; *raised = err;")
        if self.returns != NONE:
            declared.append(f"    {result} ret = {{0}};")
            drops.append("    return ret;")
        module.bodies.append("\n".join([head + " {", *declared, *self.out, "done:;", *drops, "}"]))

    # --- ownership ---

    def called(self, path):
        """How to name the start of a path in a message."""
        return "a temporary value" if path[0].startswith("temporary") else f"`{path[0]}`"

    def mutate(self, value, node):
        if value.paths is None or value.paths[0][0].startswith("temporary"):
            self.fail(node, "this changes a temporary value, so the change would be lost")
        if not value.mut:
            name = f"`{value.name}`" if value.name else "this"
            self.fail(node, f"{name} is {'a view, so it is ' if value.name in self.views else ''}read-only here")
        path, = value.paths
        self.disturb(path, value.t, value.name, node)

    def disturb(self, path, t, name, node, moved=False):
        """Note a change made through `name`. Views into memory that it may free or move are lost."""
        if any(reaches(path, held) for held in self.held):
            self.fail(node, f"this changes {self.called(path)} while a loop or statement is still using it")
        if any(reaches(path, lent) or reaches(lent, path) for _, lent in self.lent):
            self.fail(node, f"this changes {self.called(path)} while a task may still be reading it" + self.hint(path))
        self.events.append((path, moved))
        if len(path) == 1:
            self.present.discard(path[0])
        for view, paths in self.views.items() if self.module.counted(t) else ():
            if view != name and view in self.live and any(reaches(path, p) for p in paths):
                self.live.remove(view)
                self.lost[view] = node.lineno, f"`{view}` is a view into {self.called(path)}, which changed", "use `.copy()` to keep it"

    def hint(self, path):
        return ", use `.copy()` to give the task its own" if path[0].startswith("temporary") else ""

    def remedy(self, text, t, more=""):
        """What to do when a value would need two owners."""
        return f"and a {show(t)} cannot be copied" if self.module.contains(t, SINGLE) else f"use `{text}.copy()`{more}"

    def stable(self, value, start, node, pointer=False):
        """Refuse code that changes something while the same statement still uses it."""
        if not pointer and not self.module.counted(value.t):
            return      # already read: clang evaluates operands from left to right
        for path, moved in self.events[start:]:
            for p in value.paths or ():
                # A pointer to a whole variable or field survives a change of it. Anything further inside may be gone.
                inside = "*" in path or not all(part.isidentifier() for part in p[len(path):])
                if reaches(path, p) and (moved or inside or not pointer):
                    self.fail(node, f"this statement also {'moves' if moved else 'changes'} {self.called(path)}, split it into two")

    def slot(self, key, t, how="own"):
        """The number of a hidden variable. The same place in the program always gets the same one."""
        if key not in self.temps:
            self.temps[key] = self.fresh()
        local = (f"t{self.temps[key]}", t, how)
        if local not in self.locals:
            self.locals.append(local)
        return self.temps[key]

    def stored(self, value, node, role=""):
        """Give a fresh value that holds memory a temporary owner, so that it can be pointed at and is freed."""
        if value.ref:
            return self.shallow(value, value.t, node)
        if value.paths is not None or not self.module.counted(value.t):
            return value
        n = self.slot((node, role), value.t)
        path = (f"temporary {n}",)
        self.disturb(path, value.t, None, node)      # a loop frees the value of its previous round here
        return Value(f"(*{self.ctype(value.t)}$set(&t{n}, {value.c}))", value.t, (path,))

    def shallow(self, value, t, node):
        """A `T | None` that only borrows its T: from a stored T, or from a place that may be missing."""
        n, path = self.slot((node, "shallow"), t, "bits"), None
        path = (f"temporary {n}",)
        self.disturb(path, t, None, node)
        c, inner = self.ctype(t), self.ctype(t[1])
        source = value.c if value.ref else f"&{value.c}"
        return Value(f"(*({{ {inner} *p = {source}; t{n} = p ? ({c}){{true, *p}} : ({c}){{0}}; &t{n}; }}))", t,
                     (*(value.paths or ()), path), False, value.name)

    def pointee(self, t):
        return t[1] if t[0] == "?" else t

    def point(self, value, t, node):
        """What a view of type t points at, as a C pointer. It is NULL for a missing `T | None`."""
        if value.ref and value.t == t:
            return value
        if t[0] == "?" and value.t == t:
            value, c = self.stored(value, node), self.ctype(t)
            return replace(value, c=f"({{ {c} *o = &{value.c}; o->some ? &o->v : NULL; }})", paths=self.inside(value, "?"), ref=True)
        value = self.stored(self.coerce(value, self.pointee(t), node), node)
        return replace(value, c=f"&{value.c}", t=t, ref=t[0] == "?")

    def inside(self, base, part):
        return base.paths and tuple(shorten((*path, part)) for path in base.paths)

    def take(self, node, want=None):
        """A value that is about to be stored somewhere."""
        return self.give(self.coerce(self.expr(node, want), want, node), node)

    def give(self, value, node):
        """Hand a value to a new owner. That moves it if it is a whole variable of this function."""
        if value.t == NONE:
            self.fail(node, "this gives no value")
        if value.ref:
            value = self.shallow(value, value.t, node)
        if value.paths is None or not self.module.counted(value.t):
            return value
        if not self.module.owned(value.t):
            return Value(f"{self.ctype(value.t)}$clone(&{value.c})", value.t)
        text = ast.unparse(node)
        if not (isinstance(node, ast.Name) and node.id in self.own):
            why = (f"belongs to {self.called(value.paths[0])}" if not isinstance(node, ast.Name)
                   else "is a view" if node.id in self.views else "is only borrowed here")
            self.fail(node, f"`{text}` {why}, {self.remedy(text, value.t)}")
        self.disturb(value.paths[0][:1], value.t, None, node, moved=True)
        self.live.remove(text)
        self.lost[text] = node.lineno, f"`{text}` was moved away", self.remedy(text, value.t, " there to keep both")
        return Value(f"{self.ctype(value.t)}$take(&{value.c})", value.t)

    def coerce(self, value, want, node):
        if want is None or value.t == want:
            return value
        if want == F64 and value.t in LIMITS:
            return Value(f"(double)({value.c})", F64)
        if want[0] == "?" and value.t[0] != "?" and value.t != NONE:
            inner = self.give(self.coerce(value, want[1], node), node)
            return Value(f"(({self.ctype(want)}){{true, {inner.c}}})", want)
        hint = ", check that it is not None first" if value.t == ("?", want) else ""
        self.fail(node, f"expected {show(want)}, found {show(value.t)}{hint}")

    def lend(self, value, t, node):
        """A value as a function may borrow it."""
        if t[0] == "?" and self.module.counted(t) and (value.ref or value.t != t):
            if not value.ref:
                value = self.stored(self.coerce(value, t[1], node), node)
            return self.shallow(value, t, node)
        return self.coerce(self.give(value, node) if value.ref else value, t, node)

    # --- errors ---

    def raised(self, errors, node):
        """Note that these errors can happen here. Returns the C label that deals with them."""
        for error in errors:
            for _, catches, depth in reversed(self.tries):
                for name, states in catches.items():
                    if error in (name, "Error"):
                        states.append(self.closed(depth))
                if error in catches:
                    break
            else:
                if error not in self.allowed and "Error" not in self.allowed:
                    self.fail(node, f"{'any error' if error == 'Error' else error} can leave {self.node.name} here, "
                                    f"add `raises {error}` to it or use `try`")
        return self.outer()

    def outer(self):
        return f"caught{self.tries[-1][0]}" if self.tries else "failed"

    def ask(self, c, result, errors, node):
        """Finish a call that can raise: on an error, jump to whatever deals with it."""
        spot = (getattr(node, "end_lineno", 0), getattr(node, "end_col_offset", 0))
        if spot not in self.module.asks or not isinstance(node, ast.Call):
            self.fail(node, f"this can raise {' or '.join('any error' if e == 'Error' else e for e in errors)}, so write `?` after the call")
        self.module.used_asks.add(spot)
        self.risks += 1
        check = f"if (UNLIKELY(err.kind)) goto {self.raised(errors, node)};"
        return f"({{ {c}; {check} }})" if result == "void" else f"({{ {result} r = {c}; {check} r; }})"

    def combine(self, values, marks, node, build):
        """C for `build(parts)`. If a later part can raise, the finished ones wait in owners that will free them."""
        waits = [v.paths is None and self.module.counted(v.t) for v in values]
        if not any(wait and mark < self.risks for wait, mark in zip(waits, marks)):
            return build([v.c for v in values])
        lines, parts = [], []
        for i, (value, wait) in enumerate(zip(values, waits)):
            if wait:
                n, c = self.slot((node, i), value.t), self.ctype(value.t)
                lines.append(f"{c}$set(&t{n}, {value.c});")
                parts.append(f"{c}$take(&t{n})")
            else:
                n = self.fresh()
                lines.append(f"__auto_type x{n} = {value.c};")
                parts.append(f"x{n}")
        return f"({{ {' '.join(lines)} {build(parts)}; }})"

    # --- statements ---

    def block(self, body):
        for node in body:
            if self.live is None:
                self.fail(node, "this line can never run")
            getattr(self, "s_" + type(node).__name__, self.unsupported)(node)

    def unsupported(self, node, want=None):
        self.fail(node, f"{type(node).__name__} is not supported yet")

    def condition(self, node):
        value = self.expr(node, BOOL)
        if value.t != BOOL:
            self.fail(node, f"a condition must be a bool, found {show(value.t)}")
        return value.c

    def facts(self, test, outcome):
        """The names that are surely not None if this test gave this outcome."""
        if isinstance(test, ast.UnaryOp) and isinstance(test.op, ast.Not):
            return self.facts(test.operand, not outcome)
        if isinstance(test, ast.BoolOp):
            parts = [self.facts(v, outcome) for v in test.values]
            return set.union(*parts) if isinstance(test.op, ast.And) == outcome else set.intersection(*parts)
        if isinstance(test, ast.Compare) and isinstance(test.ops[0], ast.IsNot if outcome else ast.Is) and isinstance(test.left, ast.Name):
            return {test.left.id}
        return set()

    def learn(self, test, outcome, start):
        """Use what a test showed, except about names that changed while it ran."""
        self.present |= self.facts(test, outcome) - {path[0] for path, _ in self.events[start:]}

    def s_Pass(self, node):
        pass

    def s_If(self, node):
        start = len(self.events)
        self.emit(f"if ({self.condition(node.test)}) {{")
        before = self.state()
        self.learn(node.test, True, start)
        self.block(node.body)
        yes = self.state()
        self.restore(before)
        self.learn(node.test, False, start)
        self.emit("} else {")
        self.block(node.orelse)
        self.emit("}")
        self.restore(join(yes, self.state()))

    def rounds(self, once):
        """Compile a loop again until what is assumed at its start also holds after every round."""
        start = self.state()
        size, saved = len(self.out), (dict(self.vars), list(self.locals), set(self.own), set(self.named))
        while True:
            self.loops.append(([], [], len(self.scopes)))
            leave = once()
            again, breaks, _ = self.loops.pop()
            head = join(start, self.state(), *again)
            if head == start:
                return self.restore(join(leave, *breaks))
            start = head
            del self.out[size:]
            self.vars, self.locals, self.own, self.named = (type(part)(part) for part in saved)
            self.restore(start)

    def s_While(self, node):
        if node.orelse:
            self.fail(node, "`else` on a loop is not supported yet")
        forever = isinstance(node.test, ast.Constant) and node.test.value is True

        def once():
            start = len(self.events)
            self.emit(f"while ({self.condition(node.test)}) {{")
            before = self.state()
            self.learn(node.test, False, start)
            leave = None if forever else self.state()
            self.restore(before)
            self.learn(node.test, True, start)
            self.block(node.body)
            self.emit("}")
            return leave
        self.rounds(once)

    def closed(self, depth):
        """The state after leaving every `with` opened since `depth`."""
        live, views, present, lent = self.state()
        for n, name in self.scopes[depth:]:
            gone = {name, *[view for view, paths in views.items() if any(path[0] == name for path in paths)]} if name else ()
            live, lent = live.difference(gone), frozenset(item for item in lent if item[0] != n)
            views = {view: paths for view, paths in views.items() if view in live}
        return live, views, present & live, lent

    def s_With(self, node):
        call, target = node.items[0].context_expr, node.items[0].optional_vars
        method = call.func if isinstance(call, ast.Call) else None
        group = isinstance(method, ast.Name) and method.id == "tasks" and not call.args and [k.arg for k in call.keywords] in ([], ["limit"])
        lock = isinstance(method, ast.Attribute) and method.attr == "lock" and not call.args and not call.keywords
        if len(node.items) != 1 or not (group or lock) or target is None:
            self.fail(node, "write `with tasks() as group:` or `with a_lock.lock() as value:`")
        n, name, held = self.temps.setdefault((node, "with"), self.fresh()), self.loop_name(target), ()
        if name in self.groups:
            self.fail(target, f"`{name}` is already in use, pick another name here")
        depth, old = len(self.scopes), {name: self.vars.get(name)}
        if group and self.module.python:
            self.fail(node, "a module for Python cannot start tasks yet")
        if group:
            limit = self.coerce(self.expr(call.keywords[0].value, I64), I64, call).c if call.keywords else "sysconf(_SC_NPROCESSORS_ONLN)"
            self.closers[n] = f"rt_group w{n} = {{0}};", f"rt_wait(&w{n});"
            self.emit(f"rt_open(&w{n}, {limit}, {node.lineno}); {{")
            self.groups[name], self.module.threads = n, True
            self.scopes.append((n, None))
        else:
            base = self.stored(self.expr(method.value), method.value)
            if base.t[0] != "Lock":
                self.fail(node, f"this is a {show(base.t)}, not a Lock")
            self.closers[n] = f"pthread_mutex_t *w{n} = NULL;", f"rt_unlock(&w{n});"
            self.emit(f"{{ struct {self.ctype(base.t)}$box *b{n} = {base.c}.box; w{n} = &b{n}->m; rt_lock(w{n}, {node.lineno});")
            self.vars[name] = Value(f"(b{n}->value)", base.t[1], ((name,),), self.marked(target) == "mut", name)
            self.live.add(name)
            self.scopes.append((n, name))
            held = base.paths
        self.held += held
        self.opened.append(self.closers[n][1])
        self.block(node.body)
        del self.held[len(self.held) - len(held):]
        self.emit(f"{self.closers[n][1]} }}")
        if self.live is not None:
            if lock:
                self.disturb((name,), base.t[1], None, node, moved=True)      # views of the value end here
            self.restore(self.closed(depth))
        self.scopes.pop()
        self.groups.pop(name, None)
        self.forget(old if lock else {}, old)

    def leave(self, depth):
        """Emit the end of every `with` opened since `depth`, and give the state after that."""
        for n, _ in reversed(self.scopes[depth:]):
            self.emit(self.closers[n][1])
        return self.closed(depth)

    def s_Break(self, node):
        self.loops[-1][1].append(self.leave(self.loops[-1][2]))
        self.emit("break;")
        self.live = None

    def s_Continue(self, node):
        self.loops[-1][0].append(self.leave(self.loops[-1][2]))
        self.emit("continue;")
        self.live = None

    def s_For(self, node):
        if node.orelse:
            self.fail(node, "`else` on a loop is not supported yet")
        self.loop(node.target, node.iter, lambda: self.block(node.body), node)

    def loop(self, target, source, body, node):
        """Emit a loop. `body` compiles what is inside, and may be called several times."""
        index, first, n = None, None, self.fresh()
        call = source.func.id if isinstance(source, ast.Call) and isinstance(source.func, ast.Name) else None
        if call == "enumerate":
            if len(source.args) != 1 or [k.arg for k in source.keywords] not in ([], ["start"]):
                self.fail(source, "enumerate() takes one value here, and `start=` if needed")
            if not (isinstance(target, ast.Tuple) and len(target.elts) == 2):
                self.fail(node, "enumerate() needs two names")
            first = source.keywords[0].value if source.keywords else None
            index, target, source, call = target.elts[0], target.elts[1], source.args[0], None
        new, views, held, ends, client = {}, {}, (), "}", None

        def bind(target, c, t, paths):
            if isinstance(target, ast.Tuple):
                if t[0] != "tuple" or len(target.elts) != len(t) - 1:
                    self.fail(target, f"cannot unpack {show(t)} into {len(target.elts)} names")
                for i, part in enumerate(target.elts):
                    bind(part, f"{c}.f{i}_", t[i + 1], tuple((*p, f"f{i}") for p in paths))
                return
            name, mut = self.loop_name(target), self.marked(target) == "mut"
            if mut:
                self.mutate(items, target)
            place = f"{name}_{self.fresh()}" if name in new else f"{name}_"      # as in `for _, _, x in ...`
            views.pop(name, None)
            if t in SCALARS and not mut:
                self.emit(f"{self.ctype(t)} {place} = {c};")
                new[name] = Value(place, t, ((name,),), False, name)
            else:
                self.emit(f"{self.ctype(t)} *{place} = &{c};")
                views[name] = paths
                new[name] = Value(f"(*{place})", t, paths, mut, name)

        if call == "range" and 1 <= len(source.args) <= 3 and not source.keywords:
            args = [self.coerce(self.expr(a, I64), I64, a).c for a in source.args]
            low, high = args[:2] if len(args) > 1 else ("0", args[0])
            if len(args) == 3:
                self.emit(f"for (int64_t c{n} = {low}, e{n} = {high}, s{n} = rt_step({args[2]}, {node.lineno}); "
                          f"s{n} > 0 ? c{n} < e{n} : c{n} > e{n}; c{n} = rt_next(c{n}, s{n})) {{")
            else:
                self.emit(f"for (int64_t c{n} = {low}, e{n} = {high}; c{n} < e{n}; c{n}++) {{")
            name = self.loop_name(target)
            new[name] = Value(f"c{n}", I64, ((name,),), False, name)
        else:
            part = source.slice if isinstance(source, ast.Subscript) and isinstance(source.slice, ast.Slice) else None
            if part and self.peek(source.value)[0] == "list":
                source = source.value
            else:
                part = None
            pairs = (isinstance(source, ast.Call) and isinstance(source.func, ast.Attribute) and source.func.attr == "items"
                     and isinstance(target, ast.Tuple) and len(target.elts) == 2 and self.peek(source.func.value)[0] == "dict")
            source = source.func.value if pairs else source
            cut = None if part or pairs else self.cut(source)
            items = Value("", STRS) if cut else self.stored(self.expr(source), source)
            kind = items.t[0]
            if items.t == LISTENER and index is None:
                client, m = self.loop_name(target), self.slot((node, "client"), CONN)
                self.emit(f"{{ net$Listener *l{n} = &{items.c}; for (;;) {{ net$Conn$set(&t{m}, rt_accept(l{n}));")
                new[client] = Value(f"t{m}", CONN, ((client,),), True, client)
            elif kind not in ("list", "dict", "bytes"):
                self.fail(source, f"cannot loop over {show(items.t)}")
            if part and part.step:
                self.fail(source, "a slice step is not supported yet")
            start = len(self.events)
            low, high, first = [self.coerce(self.expr(b, I64), I64, b).c if b else None
                                for b in (part and part.lower, part and part.upper, first)]
            self.stable(items, start, node, pointer=self.module.owned(items.t))
            c = self.ctype(items.t)
            if not client:
                self.emit(f"{{ rt_cut l{n} = {cut[0]}; str s{n};" if cut else f"{{ {c} *l{n} = &{items.c};")
            if first:
                self.emit(f"int64_t f{n} = {first};")
            if cut:
                self.emit(f"for (int64_t i{n} = 0; {cut[1]}(&l{n}, &s{n}); i{n}++) {{")
                bind(target, f"s{n}", STR, ((f"piece {n}",),))
            elif kind == "dict":
                self.emit(f"int64_t i{n} = 0;")
                self.emit(f"for (int64_t c{n} = {c}$next(l{n}, 0); c{n} < l{n}->used; c{n} = {c}$next(l{n}, c{n} + 1), i{n}++) {{")
                bind(target.elts[0] if pairs else target, f"l{n}->entries[c{n}].key", items.t[1], self.inside(items, "{}"))
                if pairs:
                    bind(target.elts[1], f"l{n}->entries[c{n}].value", items.t[2], self.inside(items, "[]"))
            elif not client:
                self.emit(f"int64_t b{n} = {f'rt_clamp({low}, l{n}->len)' if low else 0}, "
                          f"e{n} = {f'rt_clamp({high}, l{n}->len)' if high else f'l{n}->len'};")
                self.emit(f"for (int64_t c{n} = b{n}; c{n} < e{n}; c{n}++) {{")
                bind(target, f"l{n}->data[c{n}]", U8 if kind == "bytes" else items.t[1], self.inside(items, "[]"))
            if index is not None:
                name = self.loop_name(index)
                position = f"i{n}" if cut or kind == "dict" else f"(c{n} - b{n})"
                new[name] = Value(f"rt_add({position}, f{n}, {node.lineno})" if first else position, I64, ((name,),), False, name)
            held = items.paths or ()
            ends = "} }"
        old = {name: self.vars.get(name) for name in new}
        self.vars.update(new)
        self.held += held

        def once():
            leave = None if client else self.state()      # a server never runs out of clients
            if client:      # each round owns a new connection, and closes the one before if that is still here
                self.disturb((client,), CONN, None, node)
                self.own.add(client)
            self.live |= new.keys()
            self.present -= new.keys()
            self.views.update(views)
            body()
            return leave
        self.rounds(once)
        del self.held[len(self.held) - len(held):]
        self.own.discard(client)
        self.forget(new, old)
        self.emit(ends)

    def cut(self, source):
        """For a loop over the pieces of a text: C that starts cutting it, and the C function for each next piece.
        That saves making a list of them all first."""
        method = source.func.attr if isinstance(source, ast.Call) and isinstance(source.func, ast.Attribute) else None
        if method not in ("split", "splitlines") or len(source.args) > 2 * (method == "split") or source.keywords:
            method = None
        nodes = [source.func.value, *source.args] if method else [source]
        if self.peek(nodes[0]) != STR:
            return None
        # The loop owns the text, so its body may change the variable it came from.
        given = [self.stored(self.give(self.coerce(self.expr(x, t), t, x), x), x, "cut").c for x, t in zip(nodes, (STR, STR, I64))]
        given += ["RT_SPACE", "-1"][len(given) - 1:]
        step = {"split": "part", "splitlines": "line"}.get(method, "character")
        return f"rt_start({', '.join(given)}, {source.lineno})", f"rt_next_{step}"

    def forget(self, new, old):
        """End the life of names that only exist inside a block."""
        for name in new:
            self.vars.pop(name, None)
            if old.get(name) is not None:
                self.vars[name] = old[name]

    def loop_name(self, node):
        if not isinstance(node, ast.Name):
            self.unsupported(node)
        if node.id != "_" and node.id in self.vars and node.id in self.live or self.module.known(node.id):
            self.fail(node, f"`{node.id}` is already in use, pick another name here")
        return node.id

    def s_Return(self, node):
        if (node.value is None) != (self.returns == NONE):
            self.fail(node, f"{self.node.name} returns {show(self.returns)}")
        if self.view and self.returns[0] == "?" and isinstance(node.value, ast.Constant) and node.value.value is None:
            self.emit("ret = NULL;")
        elif self.view:
            raw = self.expr(node.value, self.returns)
            if raw.paths is None and raw.t in (self.returns, self.pointee(self.returns)):
                self.fail(node, "this is a new value, so drop `view` from the return type")
            value = self.point(raw, self.returns, node.value)
            for path in value.paths:
                if path[0] not in self.borrowed:
                    self.fail(node, f"{self.called(path)} ends with this function, so return a copy instead of a view")
            self.emit(f"ret = {value.c};")
        elif node.value is not None:
            self.emit(f"ret = {self.take(node.value, self.returns).c};")
        self.emit("goto done;")
        self.live = None

    def s_Raise(self, node):
        if node.exc is None or node.cause:
            self.fail(node, "write `raise` and one new error")
        value = self.take(node.exc)
        if value.t[0] not in self.module.errors:
            self.fail(node, f"only an error can be raised, found {show(value.t)}")
        c, number = self.ctype(value.t), self.module.errors[value.t[0]]
        self.emit(f"{{ {c} e = {value.c}; err = (rt_error){{{number}, rt_box(&e, sizeof e)}}; }}")
        self.emit(f"goto {self.raised((value.t[0],), node)};")
        self.live = None

    def s_Try(self, node):
        if node.orelse or node.finalbody:
            self.fail(node, "`else` and `finally` are not supported yet")
        n, catches = self.fresh(), {}
        for handler in node.handlers:
            name = handler.type.id if isinstance(handler.type, ast.Name) else None
            if name not in self.module.errors or name in catches:
                self.fail(handler, "each `except` needs the name of one error")
            catches[name] = []
        self.tries.append((n, catches, len(self.scopes)))
        mark = len(self.opened)
        self.block(node.body)
        self.tries.pop()
        ends = [self.state()]
        self.emit(f"goto end{n};")
        self.emit(f"caught{n}:; {' '.join(reversed(dict.fromkeys(self.opened[mark:])))}")
        for handler in node.handlers:
            error, name = handler.type.id, handler.name
            if not catches[error]:
                self.fail(handler, f"nothing in this `try` can raise {error}")
            t = (error,)
            self.restore(join(*catches[error]))
            slot, c = self.slot((handler, "error"), t), self.ctype(t)
            keep = f"{c}$set(&t{slot}, *e)" if self.module.counted(t) else f"t{slot} = *e"
            self.emit(f"if (err.kind == {self.module.errors[error]}) {{ {c} *e = err.value; {keep}; free(e); err = (rt_error){{0}};")
            old = {}
            if name:
                self.disturb((name,), t, None, handler)      # the error caught before this one is freed here
                old = {name: self.vars.get(self.loop_name(ast.copy_location(ast.Name(name), handler)))}
                self.vars[name] = Value(f"t{slot}", t, ((name,),), True, name)
                self.live.add(name)
                self.own.add(name)
            self.block(handler.body)
            if self.live is not None:
                self.live.discard(name)
            self.own.discard(name)
            self.forget(old, old)
            ends.append(self.state())
            self.emit(f"goto end{n}; }}")
        if self.tries or self.allowed:
            self.emit(f"goto {self.outer()};")
        self.emit(f"end{n}:;")
        self.restore(join(*ends))

    def s_Match(self, node):
        n, given = self.fresh(), self.expr(node.subject)
        if given.t == NONE:
            self.fail(node.subject, "this gives no value")
        subject = self.stored(given, node.subject)
        self.emit(f"{{ {self.ctype(subject.t)} " + (f"*m{n} = &{subject.c};" if self.module.counted(subject.t) else f"m{n} = {subject.c};"))
        subject = Value(f"(*m{n})" if self.module.counted(subject.t) else f"m{n}", subject.t, subject.paths or ((f"match {n}",),))
        held = subject.paths if self.module.counted(subject.t) else ()
        self.held += held
        ends, missing = [], set(self.module.cases_of.get(subject.t, {"any": 0}))
        for case in node.cases:
            if self.live is None:
                self.fail(case.pattern, "an earlier case already covers this one")
            tests, names, before, start = [], {}, self.state(), len(self.events)
            sure = self.pattern(case.pattern, subject, tests, names)
            old = {name: self.vars.get(name) for name in names}
            self.emit(f"if ({' && '.join(tests) or 'true'}) {{")
            for name, value in names.items():
                self.emit(f"{self.ctype(value.t)} *{name}_ = &{value.c};")
                self.vars[name] = Value(f"(*{name}_)", value.t, value.paths, False, name)
                self.views[name] = value.paths
            self.live |= names.keys()
            self.present -= names.keys()
            if case.guard:
                self.emit(f"if ({self.condition(case.guard)}) {{")
                before = join(before, self.state())
                self.learn(case.guard, True, start)
            self.block(case.body)
            if self.live is not None:
                self.live -= names.keys()
                self.emit(f"goto matched{n};")
                ends.append(self.state())
            self.emit("} }" if case.guard else "}")
            self.forget(names, old)
            if not case.guard:
                missing -= missing if sure is True else {sure}
            self.restore(before if missing else None)
        del self.held[len(self.held) - len(held):]
        self.emit(f"matched{n}:; }}")
        self.restore(join(self.state(), *ends))

    def pattern(self, p, value, tests, names):
        """Add the C tests of a `case`, and what its names stand for. Returns True if it always fits,
        or the enum case that it covers completely."""
        t, module = value.t, self.module
        if isinstance(p, ast.MatchAs) and p.pattern is None:
            if p.name in names:
                self.fail(p, f"`{p.name}` appears twice")
            if p.name:
                names[self.loop_name(ast.copy_location(ast.Name(p.name), p))] = value
            return True
        case = p.cls if isinstance(p, ast.MatchClass) else p.value if isinstance(p, ast.MatchValue) else None
        if t in module.cases_of and isinstance(case, ast.Attribute) and isinstance(case.value, ast.Name) and case.value.id == t[0]:
            parts, inner = module.cases_of[t].get(case.attr), p.patterns if isinstance(p, ast.MatchClass) else []
            if parts is None or len(inner) != len(parts) or isinstance(p, ast.MatchClass) and p.kwd_attrs:
                self.fail(p, f"{t[0]} has no case `{case.attr}`" if parts is None else f"`{t[0]}.{case.attr}` holds {len(parts)} values")
            tests.append(f"{value.c}.tag == {list(module.cases_of[t]).index(case.attr) + 1}")
            fits = [self.pattern(sub, Value(f"{value.c}.u.{case.attr}_.f{i}_", part, self.inside(value, f"{case.attr}.{i}")), tests, names)
                    for i, (sub, part) in enumerate(zip(inner, parts))]
            return case.attr if all(fit is True for fit in fits) else None
        if isinstance(p, ast.MatchValue):
            other = self.stored(self.coerce(self.expr(p.value, t), t, p.value), p.value)
            tests.append(self.equal(value.c, other.c, t, p))
        elif isinstance(p, ast.MatchSingleton) and (t == BOOL and p.value is not None or t[0] == "?" and p.value is None):
            tests.append(f"!{value.c}.some" if p.value is None else f"{'' if p.value else '!'}{value.c}")
        elif isinstance(p, ast.MatchSequence) and t[0] == "list" and not any(isinstance(sub, ast.MatchStar) for sub in p.patterns):
            tests.append(f"{value.c}.len == {len(p.patterns)}")
            for i, sub in enumerate(p.patterns):
                self.pattern(sub, Value(f"{value.c}.data[{i}]", t[1], self.inside(value, "[]")), tests, names)
        else:
            self.fail(p, f"this pattern is not supported here, for a value of type {show(t)}")

    def s_Assign(self, node):
        if len(node.targets) != 1:
            self.fail(node, "assign one name at a time")
        target, value = node.targets[0], node.value
        pairs = [(target, value)]
        if isinstance(target, ast.Tuple):
            if not isinstance(value, ast.Tuple):
                return self.unpack(target, value)
            if len(value.elts) != len(target.elts):
                self.fail(node, "both sides need the same number of values")
            if len(target.elts) == 2 and self.swap(*target.elts, *value.elts):
                return
            pairs = list(zip(target.elts, value.elts))
        self.assign([(target, value, self.type_of(target)) for target, value in pairs])

    def unpack(self, target, node):
        value, n = self.take(node), self.fresh()
        if value.t[0] != "tuple" or len(value.t) - 1 != len(target.elts):
            self.fail(target, f"cannot unpack {show(value.t)} into {len(target.elts)} names")
        self.emit(f"{{ {self.ctype(value.t)} u{n} = {value.c};")
        for i, part in enumerate(target.elts):
            if not isinstance(part, ast.Name):
                self.fail(part, "unpack into plain names first")
            self.store(part, f"u{n}.f{i}_", Value("", value.t[i + 1]), False)
        self.emit("}")

    def swap(self, a, b, c, d):
        """`xs[i], xs[j] = xs[j], xs[i]` exchanges two values that hold memory without copying them."""
        if (ast.unparse(a), ast.unparse(b)) != (ast.unparse(d), ast.unparse(c)) or not self.module.counted(self.peek(c)):
            return False
        count = len(self.events)
        one, two = self.expr(a), self.expr(b)
        simple = one.mut and two.mut and one.t == two.t and len(self.events) == count
        if not simple or one.paths != two.paths and (reaches(one.paths[0], two.paths[0]) or reaches(two.paths[0], one.paths[0])):
            return False
        self.mutate(one, a)
        self.mutate(two, b)
        t = self.ctype(one.t)
        self.emit(f"{{ {t} *a = &{one.c}, *b = &{two.c}; {t} v = *a; *a = *b; *b = v; }}")
        return True

    def s_AnnAssign(self, node):
        if node.value is None or not isinstance(node.target, ast.Name):
            self.fail(node, "a declaration needs a name and a value")
        t = self.module.resolve(node.annotation, self.env)
        if self.type_of(node.target) not in (None, t):
            self.fail(node, f"`{node.target.id}` is already a {show(self.type_of(node.target))}")
        self.assign([(node.target, node.value, t)])

    def type_of(self, target):
        if isinstance(target, ast.Name):
            return self.vars[target.id].t if target.id in self.vars else None
        if not isinstance(target, (ast.Attribute, ast.Subscript)):
            self.unsupported(target)
        return self.peek(target)

    def assign(self, items):
        n, values = self.fresh(), []
        self.emit("{")
        for i, (target, node, want) in enumerate(items):
            raw = self.expr(node, want)
            name = target.id if isinstance(target, ast.Name) else None
            view = name in self.named if name in self.vars else (
                name is not None and self.module.owned(raw.t) and raw.paths is not None and not (isinstance(node, ast.Name) and node.id in self.own))
            known = want is not None and want[0] == "?" and raw.t[0] != "?"
            if view:
                value = self.point(raw, want or raw.t, node)
                self.emit(f"{self.ctype(self.pointee(value.t))} *v{n}_{i} = {value.c};")
                c = f"v{n}_{i}"
            else:
                value = self.give(self.coerce(raw, want, node), node)
                kind = self.ctype(value.t)
                if self.module.counted(value.t) and (len(items) > 1 or name is None):
                    # It needs an owner while the rest of the statement can still raise.
                    slot = self.slot((node, "value"), value.t)
                    self.emit(f"{kind}$set(&t{slot}, {value.c});")
                    c = f"{kind}$take(&t{slot})"
                else:
                    self.emit(f"{kind} v{n}_{i} = {value.c};")
                    c = f"v{n}_{i}"
            values.append((c, value, view, known and name))
        for (target, _, _), (c, value, view, known) in zip(items, values):
            self.store(target, c, value, view)
            if known:
                self.present.add(known)
        self.emit("}")

    def store(self, target, c, value, view):
        t = value.t
        if isinstance(target, ast.Subscript) and self.peek(target.value)[0] == "dict":
            return self.store_key(target, c, t)
        if isinstance(target, ast.Name):
            name = target.id
            if name not in self.vars:
                if self.module.known(name):
                    self.fail(target, f"`{name}` is already defined at the top level")
                place = f"{name}_" if not view or t[0] == "?" else f"(*{name}_)"
                self.vars[name] = Value(place, t, ((name,),), not view, name, view and t[0] == "?")
                self.locals.append((f"{name}_", self.pointee(t) if view else t, "view" if view else "own"))
                (self.named if view else self.own).add(name)
            place = self.vars[name]
        else:
            place = self.expr(target)
        if place.t != t:
            self.fail(target, f"this is a {show(place.t)}, not a {show(t)}")
        if view:
            self.emit(f"{name}_ = {c};")
            self.views[name] = value.paths
            self.present.discard(name)
        else:
            self.mutate(place, target)
            self.emit(f"{self.ctype(t)}$set(&{place.c}, {c});" if self.module.counted(t) else f"{place.c} = {c};")
        if isinstance(target, ast.Name):
            self.live.add(name)
            if not view:
                self.views.pop(name, None)

    def store_key(self, target, c, t):
        """`d[key] = value`, which may add the key and so move every entry."""
        base, start = self.expr(target.value), len(self.events)
        if base.t[2] != t:
            self.fail(target, f"this dictionary holds {show(base.t[2])}, not {show(t)}")
        key = self.stored(self.lend(self.expr(target.slice, base.t[1]), base.t[1], target), target, "key")
        self.stable(base, start, target, pointer=True)
        self.mutate(base, target)
        place = f"{self.ctype(base.t)}$put(&{base.c}, {key.c})"
        self.emit(f"{self.ctype(t)}$set({place}, {c});" if self.module.counted(t) else f"*{place} = {c};")

    def s_Delete(self, node):
        target = node.targets[0]
        if len(node.targets) != 1 or not isinstance(target, ast.Subscript) or self.peek(target.value)[0] != "dict":
            self.fail(node, "`del` only removes one key from a dictionary")
        base, start = self.expr(target.value), len(self.events)
        key = self.stored(self.lend(self.expr(target.slice, base.t[1]), base.t[1], target), target, "key")
        self.stable(base, start, target, pointer=True)
        start = len(self.events)
        self.mutate(base, target)
        self.stable(key, start, target)
        c, value = self.ctype(base.t), self.ctype(base.t[2])
        self.emit(f"{{ {c} *d = &{base.c}; {self.ctype(base.t[1])} k = {key.c}; {value} v; "
                  f"if (!{c}$remove(d, k, &v)) {c}$missing(k, {node.lineno}); {self.module.cloner(base.t[2], 'drop')}(&v); }}")

    def s_AugAssign(self, node):
        place, n = self.expr(node.target), self.fresh()
        self.mutate(place, node)
        self.emit(f"{{ {self.ctype(place.t)} *p{n} = &{place.c};")
        self.held += place.paths
        if place.t == STR and isinstance(node.op, ast.Add):
            value = self.stored(self.coerce(self.expr(node.value, STR), STR, node.value), node.value)
            self.held.pop()
            return self.emit(f"rt_extend(p{n}, {value.c}); }}")
        # Point at the target once, so that `xs[f()] += 1` calls f() once.
        name = f"p{n} "
        self.vars[name] = Value(f"(*p{n})", place.t, place.paths, True, place.name)
        self.live.add(name)
        old = ast.copy_location(ast.Name(name), node.target)
        value = self.take(ast.copy_location(ast.BinOp(old, node.op, node.value), node), place.t)
        self.held.pop()
        self.live.remove(name)
        self.emit(f"{self.ctype(place.t)}$set(p{n}, {value.c}); }}" if self.module.counted(place.t) else f"*p{n} = {value.c}; }}")

    def s_Assert(self, node):
        if node.msg:
            self.fail(node, "a message on assert is not supported yet")
        text, start = " ".join(self.module.segment(node.test).split()), len(self.events)
        self.emit(f'if (!({self.condition(node.test)})) rt_stop({node.lineno}, "%s", {c_string("assert failed: " + text)});')
        self.learn(node.test, True, start)

    def s_Expr(self, node):
        value = node.value
        if isinstance(value, ast.Constant) and isinstance(value.value, str):
            return
        if not isinstance(value, ast.Call):
            self.fail(node, "this line does nothing")
        name = value.func.id if isinstance(value.func, ast.Name) else None
        if name in ("print", "eprint"):
            return self.print(value, "stdout" if name == "print" else "stderr")
        if name == "exit":
            if len(value.args) != 1 or value.keywords:
                self.fail(node, "exit() takes one text or number")
            given = self.stored(self.expr(value.args[0]), value.args[0])
            if given.t not in (STR, I64):
                self.fail(node, "exit() takes one text or number")
            self.emit(f"rt_{'exit' if given.t == STR else 'leave'}({given.c});")
            self.live = None
            return
        given = self.stored(self.expr(value), value)
        if given.t[0] == "Task" and len(given.t) > 2:
            self.fail(node, f"this task can raise {' or '.join(map(show, given.t[2:]))}, so keep its handle and call `.result()?`")
        self.emit(f"(void)({given.c});")

    def print(self, node, to):
        if node.keywords:
            self.fail(node, "print() options are not supported yet")
        self.emit("{")
        writes = self.format(node.args)
        for line in ["rt_text *out = &rt_out; out->len = 0;", *writes, 'rt_put_c(out, "\\n"); rt_print(out, ' + to + "); }"]:
            self.emit(line)

    def format(self, args):
        """Emit the values of print() or an f-string. Returns the C lines that write them to `out`."""
        writes, seen = [], []
        for i, arg in enumerate(args):
            if i:
                writes.append('rt_put_c(out, " ");')
            for part in arg.values if isinstance(arg, ast.JoinedStr) else [arg]:
                if isinstance(part, ast.Constant) and isinstance(part.value, str):
                    if part.value:
                        writes.append(f"rt_put(out, {self.text(part.value.encode()).c});")
                    continue
                layout = ""
                if isinstance(part, ast.FormattedValue):
                    if part.conversion != -1:
                        self.fail(part, "!r and !s are not supported yet")
                    if part.format_spec:
                        layout = "".join(p.value if isinstance(p, ast.Constant) else "?" for p in part.format_spec.values)
                    part = part.value
                value = self.stored(self.expr(part), part)
                if value.t == NONE:
                    self.fail(part, "this gives no value")
                n, counted = self.fresh(), self.module.counted(value.t)
                self.emit(f"{self.ctype(value.t)} {'*' * counted}v{n} = {'&' * counted}{value.c};")
                seen.append((value, len(self.events), part))
                writes.append(self.write(value.t, f"(*v{n})" if counted else f"v{n}", layout, part))
        for value, start, part in seen:
            self.stable(value, start, part, pointer=self.module.owned(value.t))
        return writes

    def write(self, t, c, layout, node):
        """C that appends one value to `out`."""
        number, match = t == F64 or t in LIMITS, re.fullmatch(r"([<>]?)([1-9]\d*)?(?:\.(\d+)f)?", layout)
        if t == ("?", STR) and not layout:      # as in Python, only text inside something else gets quotes
            return f'if ({c}.some) rt_put(out, {c}.v); else rt_put_c(out, "None");'
        if layout == "c" and t == U8:
            return f"rt_put_char(out, {c});"
        if layout and (not match or not (number or t == STR) or match[3] and not number or t == F64 and not match[3]):
            self.fail(node, f"the layout `{layout}` is not supported yet for {show(t)}")
        line = (f"rt_put_fixed(out, (double){c}, {match[3]});" if layout and match[3] else f"rt_put(out, {c});" if t == STR
                else f"{self.module.helper('show', t, node.lineno)}(out, {c});")
        if not layout or not match[2]:
            return line
        right = match[1] == ">" or number and not match[1]
        return f"{{ int64_t from = out->len; {line} rt_pad(out, from, {match[2]}, {'true' if right else 'false'}); }}"

    # --- expressions ---

    def expr(self, node, want=None):
        missing = isinstance(node, ast.Constant) and node.value is None
        if want and want[0] == "?" and not missing and not isinstance(node, ast.IfExp):
            want = want[1]
        return getattr(self, "e_" + type(node).__name__, self.unsupported)(node, want)

    def text(self, data, t=STR):
        return Value(self.module.literal(data), t, (("literal text",),))

    def e_Constant(self, node, want):
        v = node.value
        if v is None:
            if not want or want[0] != "?":
                self.fail(node, f"None does not fit here, a {show(want)} is needed" if want else "cannot tell what is missing, write the type, as in `x: i64 | None = None`")
            return Value(f"(({self.ctype(want)}){{0}})", want)
        if isinstance(v, bool):
            return Value("true" if v else "false", BOOL)
        if isinstance(v, int):
            t = want if want in LIMITS else I64
            if v > LIMITS[t][1]:
                self.fail(node, f"number too large for {show(t)}")
            return Value(repr(float(v)), F64) if want == F64 else Value(f"INT64_C({v})" if t == I64 else f"(({SCALARS[t]}){v}u)", t)
        if isinstance(v, float) and v != float("inf"):
            return Value(repr(v), F64)
        if isinstance(v, str):
            return self.text(v.encode())
        if isinstance(v, bytes):
            return Value(f"((uint8_t){v[0]})", U8) if len(v) == 1 and self.module.segment(node)[-1] == "'" else self.text(v, BYTES)
        self.fail(node, f"`{v}` is not supported yet")

    def e_JoinedStr(self, node, want):
        size = len(self.out)
        writes = self.format([node])
        lines = self.out[size:]
        del self.out[size:]
        return Value(f"({{ {' '.join(lines)} rt_text o = {{0}}, *out = &o; {' '.join(writes)} rt_finish(out); }})", STR)

    def e_Name(self, node, want):
        if node.id in self.vars:
            if node.id not in self.live:
                line, before, after = self.lost.get(node.id, (0, "", ""))
                where = "in an earlier round of the loop" if line >= node.lineno else f"on line {line % FILE_LINES}"
                self.fail(node, f"{before} {where}, {after}" if line else f"`{node.id}` may not have a value here")
            value = self.vars[node.id]
            if node.id in self.views:
                value = replace(value, paths=self.views[node.id])
            if node.id in self.present and value.t[0] == "?":
                if value.ref:
                    return replace(value, c=f"(*{value.c})", t=value.t[1], ref=False)
                return replace(value, c=f"{value.c}.v", t=value.t[1], paths=self.inside(value, "?"))
            return value
        if node.id in self.module.constants:
            return self.expr(self.module.constants[node.id], want)
        self.fail(node, f"`{node.id}` is a task group, which can only `start()` tasks" if node.id in self.groups else f"`{node.id}` is not defined")

    def library(self, node):
        """The module that a name such as `math` stands for."""
        name = node.id if isinstance(node, ast.Name) and node.id not in self.vars else None
        return name if name and (node.lineno // FILE_LINES, name) in self.module.imports or name in MODULES and node.lineno > LIBRARY_LINE else None

    def e_Attribute(self, node, want):
        if self.library(node.value):
            if (node.value.id, node.attr) != ("math", "pi"):
                self.fail(node, f"{node.value.id}.{node.attr} is not supported yet")
            return Value("M_PI", F64)
        if isinstance(node.value, ast.Name) and node.value.id in self.module.enums:
            return self.case(node.value.id, node.attr, [], node)
        base = self.stored(self.expr(node.value), node.value)
        if node.attr not in self.module.fields_of.get(base.t, ()):
            self.fail(node, f"{show(base.t)} has no field `{node.attr}`" + (", check that it is not None first" if base.t[0] == "?" else ""))
        t = self.module.fields_of[base.t][node.attr][0]
        return Value(f"{base.c}.{node.attr}_", t, self.inside(base, node.attr), base.mut, base.name)

    def e_Subscript(self, node, want):
        base = self.stored(self.expr(node.value), node.value)
        kind, c, start = base.t[0], self.ctype(base.t), len(self.events)
        if kind not in ("list", "dict", "tuple", "str", "bytes"):
            self.fail(node, f"cannot index {show(base.t)}")
        if isinstance(node.slice, ast.Slice) and kind in ("list", "str", "bytes"):
            if node.slice.step:
                self.fail(node, "a slice step is not supported yet")
            low, high = [self.coerce(self.expr(b, I64), I64, b).c if b else other
                         for b, other in ((node.slice.lower, "0"), (node.slice.upper, "INT64_MAX"))]
            self.stable(base, start, node)
            if kind != "list":
                return Value(f"{kind}$slice({base.c}, {low}, {high})", base.t)
            n = self.slot((node, "slice"), base.t, "bits")
            path = (f"temporary {n}",)
            self.disturb(path, base.t, None, node)
            return Value(f"(*({{ t{n} = {c}$slice(&{base.c}, {low}, {high}); &t{n}; }}))", base.t, (*self.inside(base, "*"), path))
        if kind == "dict":
            key = self.stored(self.lend(self.expr(node.slice, base.t[1]), base.t[1], node), node, "key")
            self.stable(base, start, node, pointer=True)
            return Value(f"(*{c}$at(&{base.c}, {key.c}, {node.lineno}))", base.t[2], self.inside(base, "[]"), base.mut, base.name)
        i, access = node.slice, "at"
        if isinstance(i, ast.UnaryOp) and isinstance(i.op, ast.USub) and isinstance(i.operand, ast.Constant):
            i, access = i.operand, "end"
        if kind == "tuple":
            size = len(base.t) - 1
            at = i.value if isinstance(i, ast.Constant) and type(i.value) is int else size + 1
            at = size - at if access == "end" else at
            if not 0 <= at < size:
                self.fail(node, f"the index of a {show(base.t)} must be a number from 0 to {size - 1}")
            return Value(f"{base.c}.f{at}_", base.t[at + 1], self.inside(base, f"f{at}"), base.mut, base.name)
        index = self.coerce(self.expr(i, I64), I64, node.slice)
        self.stable(base, start, node, pointer=kind == "list")
        if kind != "list":
            return Value(f"{kind}${access}({base.c}, {index.c}, {node.lineno})", STR if kind == "str" else U8)
        return Value(f"(*{c}${access}(&{base.c}, {index.c}, {node.lineno}))", base.t[1], self.inside(base, "[]"), base.mut, base.name)

    def e_List(self, node, want):
        item = want[1] if want and want[0] == "list" else None
        if not node.elts:
            if item is None:
                self.fail(node, "write the type of an empty list, as in `xs: list[i64] = []`")
            return Value(f"(({self.ctype(want)}){{0}})", want)
        risks, values, seen = self.risks, [], []
        for e in node.elts:
            values.append(self.take(e, item))
            seen.append(len(self.events))
        types = {v.t for v in values}
        t = item or (F64 if types == {I64, F64} else values[0].t)
        values = [self.coerce(v, t, e) for v, e in zip(values, node.elts)]
        for v, start in zip(values, seen):
            self.stable(v, start, node)
        lists = self.list_of(t)
        c = self.ctype(lists)
        if risks < self.risks and self.module.counted(t):
            n = self.slot((node, "list"), lists)
            return Value(f"({{ {c}$drop(&t{n}); {' '.join(f'{c}$append(&t{n}, {v.c});' for v in values)} {c}$take(&t{n}); }})", lists)
        return Value(f"{c}$from(({self.ctype(t)}[]){{{', '.join(v.c for v in values)}}}, {len(values)})", lists)

    def list_of(self, t):
        self.module.ctype(("list", t), self.node)
        return ("list", t)

    def e_Tuple(self, node, want):
        wants = want[1:] if want and want[0] == "tuple" and len(want) - 1 == len(node.elts) else [None] * len(node.elts)
        if not node.elts:
            self.fail(node, "an empty tuple is not supported")
        values, marks, seen = [], [], []
        for e, part in zip(node.elts, wants):
            values.append(self.take(e, part))
            marks.append(self.risks)
            seen.append(len(self.events))
        for value, start in zip(values, seen):
            self.stable(value, start, node)
        t = ("tuple", *[v.t for v in values])
        c = self.module.ctype(t, node)
        return Value(self.combine(values, marks, node, lambda parts: f"(({c}){{{', '.join(parts)}}})"), t)

    def e_Dict(self, node, want):
        t = want if want and want[0] == "dict" else None
        if not node.keys:
            if t is None:
                self.fail(node, "write the type of an empty dictionary, as in `d: dict[str, i64] = {}`")
            return Value(f"(({self.ctype(t)}){{0}})", t)
        if None in node.keys:
            self.fail(node, "** is not supported yet")
        lines = []
        for k, v in zip(node.keys, node.values):
            key = self.expr(k, t and t[1])
            key = self.stored(self.lend(key, t[1] if t else key.t, k), k, "key")
            start = len(self.events)
            value = self.take(v, t and t[2])
            self.stable(key, start, v)
            t = t or ("dict", key.t, value.t)
            c = self.module.ctype(t, node)
            n = self.slot((node, "dict"), t)
            place = f"{c}$put(&t{n}, {key.c})"
            lines.append(f"{self.ctype(t[2])}$set({place}, {value.c});" if self.module.counted(t[2]) else f"*{place} = {value.c};")
        return Value(f"({{ {c}$drop(&t{n}); {' '.join(lines)} {c}$take(&t{n}); }})", t)

    def e_ListComp(self, node, want):
        size, items = len(self.out), want if want and want[0] == "list" else None

        def nest(parts):
            nonlocal items
            if not parts:
                item = self.take(node.elt, items and items[1])
                items = items or self.list_of(item.t)
                return self.emit(f"{self.ctype(items)}$append(&t{self.slot((node, 'list'), items)}, {item.c});")

            def body():
                for test in parts[0].ifs:
                    start = len(self.events)
                    self.emit(f"if (!({self.condition(test)})) continue;")
                    self.loops[-1][0].append(self.state())
                    self.learn(test, True, start)
                nest(parts[1:])
            self.loop(parts[0].target, parts[0].iter, body, node)
        nest(node.generators)
        lines = self.out[size:]
        del self.out[size:]
        c, n = self.ctype(items), self.temps[node, "list"]
        return Value(f"({{ {c}$drop(&t{n}); {' '.join(lines)} {c}$take(&t{n}); }})", items)

    def e_IfExp(self, node, want):
        start = len(self.events)
        test = self.condition(node.test)
        before = self.state()
        self.learn(node.test, True, start)
        a = self.coerce(self.expr(node.body, want), want, node.body)
        after = self.state()
        self.restore(before)
        self.learn(node.test, False, start)
        b = self.coerce(self.expr(node.orelse, want or a.t), want, node.orelse)
        if a.t != b.t and isinstance(node.body, ast.Constant):
            a = self.expr(node.body, b.t)
        if a.t != b.t:
            self.fail(node, f"both sides must have the same type, found {show(a.t)} and {show(b.t)}")
        view = self.module.counted(a.t) and a.paths is not None and b.paths is not None and not a.ref and not b.ref
        if not view:
            b = self.give(b, node.orelse)
            other, _ = self.state(), self.restore(after)
            a = self.give(a, node.body)
            after = other
        self.restore(join(after, self.state()))
        if view:
            return Value(f"(*({test} ? &{a.c} : &{b.c}))", a.t, tuple(sorted({*a.paths, *b.paths})))
        return Value(f"({test} ? {a.c} : {b.c})", a.t)

    def e_BoolOp(self, node, want):
        both, before, start, parts = isinstance(node.op, ast.And), set(self.present), len(self.events), []
        for v in node.values:
            parts.append(self.condition(v))
            self.learn(v, both, start)      # the next part only runs after this outcome
        self.present &= before
        return Value(f"({(' && ' if both else ' || ').join(parts)})", BOOL)

    def e_UnaryOp(self, node, want):
        if isinstance(node.op, ast.Not):
            return Value(f"(!{self.condition(node.operand)})", BOOL)
        value = self.expr(node.operand, want)
        if isinstance(node.op, ast.USub) and value.t in (I64, F64):
            if value.t == F64 or isinstance(node.operand, ast.Constant):
                return Value(f"(-{value.c})", value.t)
            return Value(f"rt_sub(0, {value.c}, {node.lineno})", I64)
        self.fail(node, f"this sign is not supported on {show(value.t)}")

    def second(self, first, right, node, want=None):
        """Compile the right side of an operator whose left side is already compiled."""
        start = len(self.events)
        value = self.stored(self.expr(right, want), right)
        self.stable(first, start, node)
        return value

    def e_BinOp(self, node, want):
        sign, line = OPERATORS.get(type(node.op)), node.lineno
        if sign is None:
            self.fail(node, "this operator is not supported yet")
        if sign == "*" and isinstance(node.left, ast.List) and len(node.left.elts) == 1:
            item = self.take(node.left.elts[0], want[1] if want and want[0] == "list" else None)
            if self.module.counted(item.t):
                self.fail(node, "repeat only works for numbers, bools and structs of them, append copies instead")
            count = self.coerce(self.expr(node.right, I64), I64, node.right)
            t = self.list_of(item.t)
            return Value(f"{self.ctype(t)}$fill({item.c}, {count.c})", t)
        a = self.expr(node.left)
        if a.t[0] in self.module.structs:
            return self.call_method(a, OPERATOR_METHODS[sign], [node.right], [], node)
        a = self.stored(a, node.left)
        b = self.second(a, node.right, node, a.t if a.t in LIMITS else None)
        if a.t in (STR, BYTES) and (sign, b.t) in (("+", a.t), ("*", I64)):
            return Value(f"rt_{'concat' if sign == '+' else 'repeat'}({a.c}, {b.c})", a.t)
        if a.t != b.t and b.t in LIMITS and isinstance(node.left, ast.Constant):
            a = self.expr(node.left, b.t)
        numbers = (F64, *LIMITS)
        if a.t not in numbers or b.t not in numbers:
            self.fail(node, f"cannot use {sign} on {show(a.t)} and {show(b.t)}")
        if sign == "/":
            return Value(f"((double){a.c} / (double){b.c})", F64)
        if F64 not in (a.t, b.t):
            name = {"+": "add", "-": "sub", "*": "mul", "//": "floordiv", "%": "mod"}.get(sign)
            if name is None:
                self.fail(node, "** needs an f64")
            if a.t != b.t:
                self.fail(node, f"cannot use {sign} on {show(a.t)} and {show(b.t)}, convert one of them")
            return Value(f"rt_{name}{SUFFIX[a.t]}({a.c}, {b.c}, {line})", a.t)
        if sign == "**":
            return Value(f"pow({a.c}, {b.c})", F64)
        if sign not in "+-*":
            self.fail(node, f"{sign} is only supported on whole numbers")
        return Value(f"((double){a.c} {sign} (double){b.c})", F64)

    def equal(self, a, b, t, node):
        return f"({a} == {b})" if t in SCALARS else f"{self.module.helper('eq', t, node.lineno)}({a}, {b})"

    def e_Compare(self, node, want):
        if len(node.ops) != 1:      # a < b < c is a < b and b < c
            if not hasattr(node, "chain"):
                sides = [node.left, *node.comparators]
                for part in [part for side in sides[1:-1] for part in ast.walk(side)]:
                    if isinstance(part, ast.Call) and ast.unparse(part.func) not in ("len", "abs", "min", "max"):
                        self.fail(node, "the call in the middle would run twice, so give its result a name first")
                pairs = [ast.Compare(a, [op], [b]) for a, op, b in zip(copy.deepcopy(sides), node.ops, sides[1:])]
                node.chain = ast.copy_location(ast.BoolOp(ast.And(), [ast.copy_location(pair, node) for pair in pairs]), node)
            return self.expr(node.chain, want)
        op, left, right = node.ops[0], node.left, node.comparators[0]
        if isinstance(op, (ast.Is, ast.IsNot)):
            return self.is_none(left, right, isinstance(op, ast.Is), node)
        if isinstance(op, (ast.In, ast.NotIn)):
            found = self.contains(left, right, node)
            return Value(found if isinstance(op, ast.In) else f"(!{found})", BOOL)
        sign, method = COMPARISONS[type(op)]
        a = self.expr(left)
        if a.t[0] in self.module.structs and self.module.method(a.t, method):
            return self.call_method(a, method, [right], [], node)
        if a.t[0] == "?":
            a = self.lend(a, a.t, left)
        a = self.stored(a, left)
        start, b = len(self.events), self.expr(right, a.t)
        if a.t == NONE or b.t == NONE:
            self.fail(node, "this gives no value")
        if a.t != b.t and isinstance(left, ast.Constant):
            a = self.expr(left, b.t)
        if "?" in (a.t[0], b.t[0]) and sign in ("==", "!="):
            t = a.t if a.t[0] == "?" else b.t
            a, b = self.stored(self.lend(a, t, left), left, "optional"), self.lend(b, t, right)
        b = self.stored(b, right)
        self.stable(a, start, node)
        if a.t != b.t:
            self.fail(node, f"cannot compare {show(a.t)} with {show(b.t)}, convert one of them")
        if a.t in SCALARS:
            return Value(f"({a.c} {sign} {b.c})", BOOL)
        if sign in ("==", "!="):
            return Value(f"({'!' if sign == '!=' else ''}{self.equal(a.c, b.c, a.t, node)})", BOOL)
        # cmp gives 2 when neither is smaller, so that a nan makes all four of these false.
        order = f"{self.module.helper('cmp', a.t, node.lineno)}({a.c}, {b.c})"
        return Value({"<": f"({order} == -1)", ">": f"({order} == 1)", "<=": f"((unsigned)({order} + 1) <= 1)",
                      ">=": f"((unsigned){order} <= 1)"}[sign], BOOL)

    def is_none(self, left, right, wanted, node):
        if not (isinstance(right, ast.Constant) and right.value is None):
            self.fail(node, "`is` only works with None")
        a = self.expr(left)
        if a.t[0] == "?":
            missing = f"({a.c} == NULL)" if a.ref else f"(!{self.stored(a, left).c}.some)"
        elif isinstance(left, ast.Name) and self.vars[left.id].t[0] == "?":
            missing = "false"
        else:
            self.fail(node, f"this is a {show(a.t)}, which is never None")
        return Value(missing if wanted else f"(!{missing})", BOOL)

    def contains(self, left, right, node):
        """C for `left in right`."""
        t = self.peek(right)
        want = {"list": t[1:2], "dict": t[1:2], "str": (STR,), "bytes": (U8,)}.get(t[0])
        if not want:
            self.fail(node, f"cannot look inside {show(t)} with `in`")
        a = self.stored(self.lend(self.expr(left, want[0]), want[0], left), left)
        b = self.second(a, right, node)
        if t[0] == "dict":
            return f"({self.ctype(t)}$find(&{b.c}, {a.c}) != NULL)"
        name = {"str": "rt_find", "bytes": "rt_has_byte"}.get(t[0]) or self.module.helper("has", t, node.lineno)
        return f"({{ {self.ctype(a.t)} x = {a.c}; {name}({b.c}, x){' != NULL' if t[0] == 'str' else ''}; }})"

    # --- calls ---

    def match(self, names, args, keywords, defaults, node):
        """Line up call arguments with parameter names."""
        given = dict(zip(names, args))
        for k in keywords:
            if k.arg not in names or k.arg in given:
                self.fail(node, f"unexpected argument `{k.arg}`")
            given[k.arg] = k.value
        missing = [n for n in names if n not in given and defaults.get(n) is None]
        if missing or len(args) > len(names):
            self.fail(node, f"missing argument `{missing[0]}`" if missing else "too many arguments")
        return [given.get(n, defaults.get(n)) for n in names]

    def bind(self, params, nodes, env):
        """Compile arguments, learning T, K and so on from their types.
        Gives each value, its type, and how many errors were possible and changes made by then."""
        result = []
        for p, node in zip(params, nodes):
            annotation = p.annotation
            if annotation is None:
                self.fail(p, f"`{p.arg}` needs a type")
            known = all(env.get(n.id, True) for n in ast.walk(annotation) if isinstance(n, ast.Name))
            value = self.expr(node, self.module.resolve(annotation, env) if known else None)
            self.module.unify(annotation, value.t, env)
            t = self.module.resolve(annotation, env)
            if self.module.marks.get((p.lineno, p.col_offset)) == "move":
                value = self.give(self.coerce(value, t, node), node)
            result.append((value, t, self.risks, len(self.events)))
        return result

    def call(self, function, owner, env, receiver, args, keywords, node):
        params, module = function.args.args, self.module
        if receiver and not params:
            self.fail(node, f"{function.name} needs `self`")
        env = {**env, **{p.name: None for p in function.type_params}}
        rest = params[1:] if receiver else params
        start, risks = len(self.events), self.risks
        nodes = self.match([p.arg for p in rest], args, keywords, {}, node)
        bound = self.bind(rest, nodes, env)
        if receiver:
            bound, nodes = [(receiver, owner, risks, start), *bound], [None, *nodes]
        words = [module.marks.get((p.lineno, p.col_offset)) for p in params]
        for (value, t, _, since), word in zip(bound, words):
            self.stable(value, since, node, pointer=word == "mut" or module.owned(t))
        pieces, pointers = [], []
        for p, a, word, (value, t, _, _) in zip(params, nodes, words, bound):
            mut, given = word == "mut", self.marked(a) if a is not None else None
            if a is not None and given != ("mut" if mut else None):
                self.fail(a, f"write `mut {ast.unparse(a)}`, because {function.name} changes it" if mut
                          else f"drop `{given}`, {function.name} {'takes this over anyway' if word else 'only reads this'}")
            if mut:
                self.mutate(value, a or node)
                if value.t != t:
                    self.fail(a, f"expected {show(t)}, found {show(value.t)}")
            elif word != "move":
                value = self.lend(value, t, a or node)
            if mut or word != "move" and module.counted(t):
                value = self.stored(value, a or node, "" if a else "self")
                for others, other_mut, _ in pointers:
                    if (mut or other_mut) and any(reaches(x, y) or reaches(y, x) for x in value.paths for y in others):
                        self.fail(node, f"{self.called(value.paths[0])} is passed twice while {function.name} changes it")
                pointers.append((value.paths, mut, t))
                value = Value(f"&{value.c}", NONE, value.paths)
            pieces.append(value)
        returns = module.resolve(function.returns, env) if function.returns else NONE
        view = function.returns and module.marks.get((function.returns.lineno, function.returns.col_offset)) == "view"
        errors, name = module.raises_of(function), module.instance(function, owner, env, self.line_of(node))
        c = self.combine(pieces, [mark for _, _, mark, _ in bound], node,
                         lambda parts: f"{name}({', '.join(parts + ['&err'] * bool(errors))})")
        if errors:
            c = self.ask(c, f"{self.ctype(self.pointee(returns))} *" if view else self.ctype(returns), errors, node)
        if not view:
            return Value(c, returns)
        # The view may point into any argument that can hold such a value.
        inner = self.pointee(returns)
        paths = {shorten((*path, "*")) for paths, _, t in pointers if module.holds(t, inner) for path in paths}
        if not paths:
            self.fail(function, f"no argument of {function.name} can hold a {show(inner)}, so it cannot return a view of one")
        return Value(c if returns[0] == "?" else f"(*{c})", returns, tuple(sorted(paths)), ref=returns[0] == "?")

    def start(self, group, node):
        """`group.start(f, ...)` runs f(...) as a task. Gives its handle, a Task[result, errors...]."""
        module, function = self.module, node.args and isinstance(node.args[0], ast.Name) and self.module.functions.get(node.args[0].id)
        if not function:
            self.fail(node, "start() takes the name of a function, and then its arguments")
        params, env, at = function.args.args, {p.name: None for p in function.type_params}, len(self.events)
        nodes = self.match([p.arg for p in params], node.args[1:], node.keywords, {}, node)
        bound = self.bind(params, nodes, env)
        returns, errors = module.resolve(function.returns, env) if function.returns else NONE, module.raises_of(function)
        words = [module.marks.get((p.lineno, p.col_offset)) for p in params]
        if "mut" in words:
            self.fail(node, f"a task cannot change a value of its caller, so let {function.name} take it over with `move`, or share a Lock")
        if function.returns and module.marks.get((function.returns.lineno, function.returns.col_offset)) == "view" or "Error" in errors:
            self.fail(node, f"a task cannot return a view, so let {function.name} return a copy" if "Error" not in errors
                      else f"{function.name} must name the errors it raises, to run as a task")
        lent, pieces, keeps, own = [], [], [], {f"temporary {c[1:]}" for c, _, how in self.locals if how != "bits"}
        for a, word, (value, t, _, since) in zip(nodes, words, bound):
            self.stable(value, since, node, pointer=module.owned(t))
            if self.marked(a):
                self.fail(a, f"drop `{self.marked(a)}`, a task takes over or only reads what it is given")
            if module.contains(t, {"Task"}):
                self.fail(a, "a task cannot be given the handle of another one")
            if word != "move" and module.owned(t):      # lent until the group ends, so the job only needs a shallow copy
                value = self.lend(value, t, a)
                paths = [path for path in value.paths or () if path[0] in own or not path[0].startswith("temporary")]
                for path in paths:
                    if dict((name, n) for n, name in self.scopes if name).get(path[0], 0) > group:
                        self.fail(a, f"`{path[0]}` is only locked here, but the task may run longer, so open its group inside this `with`")
                lent += paths
            elif word != "move":
                value = self.give(self.coerce(value, t, a), a)
            keeps.append(word != "move" and value.paths is None and module.counted(t))
            pieces.append(value)
        t = ("Task", returns, *[(error,) for error in errors])
        if module.contains(returns, {"Task"}):
            self.fail(node, "a task cannot return the handle of another one")
        c, kinds = module.ctype(t, node), [module.ctype(t, node) for _, t, _, _ in bound]
        job = f"{self.cname}$job{self.temps.setdefault((node, 'job'), self.fresh())}"
        fields = [f"{kind} a{i};" for i, kind in enumerate(kinds)] + [f"{self.ctype(returns)} value;"] * (returns != NONE)
        given = [f"{'&' * (word != 'move' and module.counted(t))}j->a{i}" for i, (word, (_, t, _, _)) in enumerate(zip(words, bound))]
        run = f"{module.instance(function, None, env, node.lineno)}({', '.join(given + ['&job->err'] * bool(errors))});"
        module.jobs[job] = "\n".join([
            f"struct {job} {{ rt_job job; {' '.join(fields)} }};", f"static void {job}$run(rt_job *job) {{", f"    struct {job} *j = (void *)job;",
            f"    {'j->value = ' * (returns != NONE)}{run}", *[f"    {kind}$drop(&j->a{i});" for i, (kind, keep) in enumerate(zip(kinds, keeps)) if keep], "}",
            f"static void {job}$end(rt_job *job) {{ {f'{self.ctype(returns)}$drop(&((struct {job} *)job)->value);' if module.counted(returns) else ''} }}"])

        def build(parts):
            ready = " ".join(f"{kind} a{i} = {part};" for i, (kind, part) in enumerate(zip(kinds, parts)))
            put = " ".join(f"j->a{i} = a{i};" for i in range(len(parts)))
            return (f"({{ {ready} struct {job} *j = rt_resize(NULL, 1, sizeof *j); *j = (struct {job}){{.job = {{.run = {job}$run, .end = {job}$end}}}}; {put} "
                    f"rt_begin(&w{group}, &j->job, {node.lineno}); ({c}){{&j->job, {'&j->value' if returns != NONE else 'NULL'}}}; }})")
        code = self.combine(pieces, [mark for _, _, mark, _ in bound], node, build)
        for path in lent:
            for changed, moved in self.events[at:]:
                if reaches(changed, path) or reaches(path, changed):
                    self.fail(node, f"this statement also changes {self.called(changed)}, " + (self.hint(path)[2:] or "split it into two"))
        self.lent |= {(group, path) for path in lent}
        return Value(code, t)

    def result(self, base, node):
        """`handle.result()` waits for a task. Gives a view of its result, or raises its error."""
        returns, errors, base = base.t[1], [name for name, in base.t[2:]], self.stored(base, node, "self")
        c = f"rt_result({base.c}.job, {node.lineno}, &err)"
        if returns == NONE:
            return Value(self.ask(c, "void", errors, node) if errors else c, NONE)
        kind = f"{self.ctype(returns)} *"
        c = f"({{ {self.ctype(base.t)} *h = &{base.c}; rt_result(h->job, {node.lineno}, &err); h->value; }})"
        return Value(f"(*{self.ask(c, kind, errors, node) if errors else c})", returns, self.inside(base, "result()"))

    def net_Conn_method(self, base, name, args, node):
        start = len(self.events)
        if name == "read_line":
            limit = args + [k.value for k in node.keywords if k.arg == "limit"]
            if len(limit) != 1 or len(args) + len(node.keywords) != 1:
                self.fail(node, "read_line() needs `limit=`, the most bytes a line may have, so that no client can fill the memory")
            limit, t = self.coerce(self.expr(limit[0], I64), I64, node).c, ("?", STR)
            self.stable(base, start, node, pointer=True)
            self.mutate(base, node)
            c = self.module.ctype(t, node)
            return Value(self.ask(f"({{ {c} o = {{0}}; o.some = rt_read_line(&{base.c}, {limit}, &o.v, &err); o; }})", c, ("IoError",), node), t)
        if name == "write" and len(args) == 1 and not node.keywords:
            _, text = self.operands(args, [STR], base)
            self.mutate(base, node)
            return Value(self.ask(f"rt_write(&{base.c}, {text.c}, &err)", "void", ("IoError",), node), NONE)

    def call_method(self, receiver, name, args, keywords, node):
        method = self.module.method(receiver.t, name)
        if method is None:
            self.fail(node, f"{show(receiver.t)} has no function `{name}`" + (", check that it is not None first" if receiver.t[0] == "?" else ""))
        receiver = self.stored(receiver, node, "self")
        return self.call(method, receiver.t, self.module.struct_env(receiver.t), receiver, args, keywords, node)

    def construct(self, name, t, node):
        struct = self.module.structs[name]
        env = self.module.struct_env(t) if t else {p.name: None for p in struct.type_params}
        parts = [p for p in struct.body if isinstance(p, ast.AnnAssign)]
        names = [p.target.id for p in parts]
        nodes = self.match(names, node.args, node.keywords, {p.target.id: p.value for p in parts}, node)
        # Learn T first from the arguments that show it, then compile them all with their full types.
        if None in env.values():
            for p, a in zip(parts, nodes):
                unclear = any(env.get(n.id, True) is None for n in ast.walk(p.annotation) if isinstance(n, ast.Name))
                if unclear and ast.unparse(a) not in ("[]", "{}", "None"):
                    self.module.unify(p.annotation, self.peek(a), env)
            if None in env.values():
                self.fail(node, f"cannot tell the full type, write `x: {name}[...] = {name}(...)`")
        t = (name, *env.values())
        c = self.module.ctype(t, node)
        return self.build(t, [(self.module.fields_of[t][n][0], a) for n, a in zip(names, nodes)], node,
                          lambda values: f"(({c}){{{', '.join(f'.{n}_ = {v}' for n, v in zip(names, values))}}})")

    def build(self, t, parts, node, write):
        """A new value made of `parts`, which are (type, expression) pairs."""
        values, marks, seen = [], [], []
        for want, part in parts:
            values.append(self.take(part, want))
            marks.append(self.risks)
            seen.append(len(self.events))
        for value, start in zip(values, seen):
            self.stable(value, start, node)
        return Value(self.combine(values, marks, node, write), t)

    def case(self, name, case, args, node):
        """`Json.Number(1.0)` or `Json.Null`."""
        cases = self.module.cases_of[(name,)]
        if case not in cases:
            self.fail(node, f"{name} has no case `{case}`")
        if len(args) != len(cases[case]):
            self.fail(node, f"`{name}.{case}` holds {len(cases[case])} values, found {len(args)}")
        c, tag = self.ctype((name,)), list(cases).index(case) + 1
        return self.build((name,), list(zip(cases[case], args)), node, lambda values:
                          f"(({c}){{.tag = {tag}" + (f", .u.{case}_ = {{{', '.join(values)}}}" if values else "") + "})")

    def e_Call(self, node, want):
        value, spot = self.called_value(node, want), (node.end_lineno, node.end_col_offset)
        if spot in self.module.asks and spot not in self.module.used_asks:
            self.fail(node, "this cannot raise, so drop the `?`")
        return value

    def called_value(self, node, want):
        f, args, module = node.func, node.args, self.module
        if isinstance(f, ast.Subscript) and isinstance(f.value, ast.Name) and f.value.id in module.structs:
            return self.construct(f.value.id, module.resolve(f, self.env), node)
        if isinstance(f, ast.Name):
            if f.id in module.structs:
                generic = module.structs[f.id].type_params
                return self.construct(f.id, want if want and want[0] == f.id else None if generic else (f.id,), node)
            if f.id in module.functions:
                return self.call(module.functions[f.id], None, {}, None, args, node.keywords, node)
            return self.builtin(f.id, args, node, want)
        if not isinstance(f, ast.Attribute):
            self.unsupported(f)
        if self.library(f.value):
            return self.library_call(f.value.id, f.attr, args, node)
        if isinstance(f.value, ast.Name) and f.value.id in self.groups and f.attr == "start":
            return self.start(self.groups[f.value.id], node)
        if isinstance(f.value, ast.Name) and f.value.id in module.enums:
            if node.keywords:
                self.fail(node, "the values of an enum case have no names")
            return self.case(f.value.id, f.attr, args, node)
        base = self.expr(f.value)
        if f.attr == "copy" and not args and not module.method(base.t, "copy"):
            if module.contains(base.t, SINGLE):
                self.fail(node, f"a {show(base.t)} cannot be copied")
            if base.ref:
                base = self.shallow(base, base.t, f.value)
            if base.paths is None or not module.counted(base.t):
                return Value(base.c, base.t)
            return Value(f"{self.ctype(base.t)}$clone(&{base.c})", base.t)
        if base.t[0] == "Task" and f.attr == "result" and not args and not node.keywords:
            return self.result(base, node)
        if base.t[0] == "Lock" and f.attr == "lock":
            self.fail(node, "write `with ....lock() as value:`, so that the lock always opens again")
        if base.t[0] in ("str", "bytes", "list", "dict") and not node.keywords or base.t == CONN:
            value = getattr(self, f"{base.t[0].replace('.', '_')}_method")(self.stored(base, f.value), f.attr, args, node)
            if value:
                return value
        return self.call_method(base, f.attr, args, node.keywords, node)

    def operands(self, nodes, wants, base=None):
        """Arguments of a built-in function, which still belong to someone else."""
        values, seen = [base] if base else [], [len(self.events)] if base else []
        for node, want in zip(nodes, wants):
            values.append(self.stored(self.lend(self.expr(node, want), want, node), node))
            seen.append(len(self.events))
        for value, start in zip(values, seen):
            self.stable(value, start, self.node if not nodes else nodes[-1], pointer=value is base and self.module.owned(value.t))
        return values

    def str_method(self, base, name, args, node):
        if name not in TEXT_METHODS:
            return None
        wants, needed, result, c = TEXT_METHODS[name]
        if not needed <= len(args) <= len(wants):
            self.fail(node, f"{name}() takes {needed}{f' to {len(wants)}' if len(wants) != needed else ''} values")
        given = [value.c for value in self.operands(args, wants, base)]
        given += [{STR: "RT_SPACE", I64: "-1"}[want] for want in wants[len(args):]]
        if name == "lower":
            count, table = lower_map()
            self.module.tables = [table]
            given += ["rt_lower_map", str(count)]
        return Value(f"{c}({', '.join(given + [str(node.lineno)] * (name == 'split'))})", result)

    def bytes_method(self, base, name, args, node):
        return Value(f"rt_compact({base.c})", BYTES) if name == "compact" and not args else None

    def list_method(self, base, name, args, node):
        c, start, t = self.ctype(base.t), len(self.events), base.t[1]
        if name == "append" and len(args) == 1:
            item = self.take(args[0], t)
            self.stable(base, start, node, pointer=True)
            self.mutate(base, node)
            return Value(f"{c}$append(&{base.c}, {item.c})", NONE)
        if name == "pop" and not args:
            self.mutate(base, node)
            return Value(f"{c}$pop(&{base.c}, {node.lineno})", t)
        if name == "reverse" and not args:
            self.mutate(base, node)
            return Value(f"{c}$reverse(&{base.c})", NONE)
        if name == "extend" and len(args) == 1:
            if self.module.owned(t):
                self.fail(node, f"extend() cannot copy {show(t)}, append the items one by one")
            more = self.stored(self.expr(args[0], base.t), args[0])
            if more.t != base.t and (more.t, t) != (BYTES, U8):
                self.fail(node, f"expected {show(base.t)}, found {show(more.t)}")
            self.stable(base, start, node, pointer=True)
            self.mutate(base, node)
            return Value(f"({{ {c} *l = &{base.c}; {self.ctype(more.t)} *m = &{more.c}; {c}$extend(l, m->data, m->len); }})", NONE)

    def dict_method(self, base, name, args, node):
        c, (_, k, v), start = self.ctype(base.t), base.t, len(self.events)
        if name == "get" and len(args) == 1:
            _, key = self.operands(args, [k], base)
            self.module.ctype(("?", v), node)
            return Value(f"{c}$find(&{base.c}, {key.c})", ("?", v), self.inside(base, "[]"), False, base.name, True)
        if name == "get" and len(args) == 2:
            _, key, other = self.operands(args, [k, v], base)
            kinds = self.ctype(k), self.ctype(v)
            if not self.module.counted(v):
                return Value(f"({{ {kinds[0]} k = {key.c}; {kinds[1]} o = {other.c}, *p = {c}$find(&{base.c}, k); p ? *p : o; }})", v)
            return Value(f"(*({{ {kinds[0]} k = {key.c}; {kinds[1]} *o = &{other.c}, *p = {c}$find(&{base.c}, k); p ? p : o; }}))", v,
                         tuple(sorted({*self.inside(base, "[]"), *other.paths})))
        if name == "pop" and len(args) == 2 and isinstance(args[1], ast.Constant) and args[1].value is None:
            _, key = self.operands(args[:1], [k], base)
            self.mutate(base, node)
            t = ("?", v)
            return Value(f"({{ {self.module.ctype(t, node)} o = {{0}}; o.some = {c}$remove(&{base.c}, {key.c}, &o.v); o; }})", t)
        if name in ("keys", "values", "items") and not args:
            return self.entries(base, name, node)

    def entries(self, base, name, node):
        """The keys, the values or both of a dictionary, as a new list."""
        c, (_, k, v) = self.ctype(base.t), base.t
        if name != "keys" and self.module.owned(v):
            self.fail(node, f"{name}() would copy every {show(v)}, use `for key, value in {ast.unparse(node.func.value)}.items()`")
        t = {"keys": k, "values": v, "items": ("tuple", k, v)}[name]
        self.module.ctype(t, node)
        lists = self.ctype(self.list_of(t))
        key, value = f"{self.module.cloner(k)}(&d->entries[i].key)", f"{self.module.cloner(v)}(&d->entries[i].value)"
        item = {"keys": key, "values": value, "items": f"({self.ctype(t)}){{{key}, {value}}}"}[name]
        return Value(f"({{ {c} *d = &{base.c}; {lists} r = {lists}$new(d->len); int64_t n = 0; "
                     f"for (int64_t i = {c}$next(d, 0); i < d->used; i = {c}$next(d, i + 1)) r.data[n++] = {item}; r; }})", ("list", t))

    def sort(self, node):
        if len(node.args) != 1 or [k.arg for k in node.keywords] not in ([], ["key"]):
            self.fail(node, "sorted() takes one list or dictionary, and `key=` if needed")
        source = node.args[0]
        items = self.expr(source)
        if items.t[0] == "dict":
            items = self.entries(self.stored(items, source), "keys", node)
        if items.t[0] != "list":
            self.fail(node, f"cannot sort {show(items.t)}")
        if items.paths is not None:
            if self.module.owned(items.t[1]):
                self.fail(node, f"the sorted list needs its own items, use `sorted({ast.unparse(source)}.copy())`")
            items = Value(f"{self.ctype(items.t)}$clone(&{items.c})", items.t)
        t, c, n = items.t, self.ctype(items.t), self.slot((node, "items"), items.t)
        lines, keys, m = [f"{c}$set(&t{n}, {items.c});"], t, n
        if node.keywords:
            key = node.keywords[0].value
            if not isinstance(key, ast.Lambda) or len(key.args.args) != 1:
                self.fail(node, "`key` must be a `lambda` with one name")
            name = f"sorted {n}"
            self.vars[name] = Value(f"t{n}", t, ((name,),), False, name)
            self.live.add(name)
            each = ast.comprehension(ast.Name(key.args.args[0].arg), ast.Name(name), [], 0)
            made = self.expr(ast.fix_missing_locations(ast.copy_location(ast.ListComp(key.body, [each]), key)))
            keys, m = made.t, self.slot((node, "keys"), made.t)
            lines.append(f"{self.ctype(keys)}$set(&t{m}, {made.c});")
            del self.vars[name]
            self.live.remove(name)
        order = self.module.sorter(keys[1], node.lineno)
        return Value(f"({{ {' '.join(lines)} {c}$arrange(&t{n}, {order}(t{m}.data, t{m}.len)); {c}$take(&t{n}); }})", t)

    def library_call(self, library, name, args, node):
        full = f"{library}.{name}"
        if full in self.module.functions:
            return self.call(self.module.functions[full], None, {}, None, args, node.keywords, node)
        if library == "math" and name in MATH and len(args) == 1 and not node.keywords:
            return Value(f"{name}({self.coerce(self.expr(args[0], F64), F64, node).c})", F64)
        if full == "net.listen" and len(args) == 1 and not node.keywords:
            self.module.ctype(LISTENER, node)
            return Value(self.ask(f"rt_listen({self.operands(args, [STR])[0].c}, &err)", "net$Listener", ("IoError",), node), LISTENER)
        if full == "time.time" and not args and not node.keywords:
            return Value("rt_time()", F64)
        if full == "fs.write_text" and len(args) == 2 and not node.keywords:
            path, text = self.operands(args, [STR, STR])
            return Value(self.ask(f"rt_write_file({path.c}, {text.c}, &err)", "void", ("IoError",), node), NONE)
        if full == "fs.sha256" and len(args) == 1 and not node.keywords:
            return Value(self.ask(f"rt_sha256({self.operands(args, [STR])[0].c}, &err)", "str", ("IoError",), node), STR)
        if full == "fs.scan" and len(args) == 1 and not node.keywords:
            t = ("list", ("tuple", STR, I64, I64))
            c, item = self.module.ctype(t, node), self.module.ctype(t[1], node)
            code = (f"({{ rt_finds found = rt_scan({self.operands(args, [STR])[0].c}, &err); {c} l = {c}$new(found.len); for (int64_t i = 0; i < found.len; i++) "
                    f"l.data[i] = ({item}){{found.data[i].path, found.data[i].size, found.data[i].time}}; free(found.data); l; }})")
            return Value(self.ask(code, c, ("IoError",), node), t)
        if len(args) != 1 or node.keywords or full not in ("fs.read_text", "fs.read_bytes", "utf8.encode", "utf8.decode"):
            self.fail(node, f"{full} is not supported yet with these arguments")
        if library == "fs":
            path, = self.operands(args, [STR])
            text = name == "read_text"
            return Value(self.ask(f"rt_read_file({path.c}, {'true' if text else 'false'}, &err)", "str", ("IoError",), node), STR if text else BYTES)
        if name == "encode":
            return Value(f"rt_share({self.operands(args, [STR])[0].c})", BYTES)
        given = self.stored(self.expr(args[0], BYTES), args[0])
        if given.t == BYTES:
            return Value(self.ask(f"rt_decode({given.c}, &err)", "str", ("ValueError",), node), STR)
        given = self.coerce(given, ("list", U8), args[0])
        c = f"({{ {self.ctype(given.t)} *l = &{given.c}; rt_decode_list(l->data, l->len, &err); }})"
        return Value(self.ask(c, "str", ("ValueError",), node), STR)

    def builtin(self, name, args, node, want):
        if name == "sorted":
            return self.sort(node)
        if name == "Lock" and len(args) == 1 and not node.keywords:
            value = self.take(args[0], want[1] if want and want[0] == "Lock" else None)
            t = ("Lock", value.t)
            return Value(f"{self.module.ctype(t, node)}$new({value.c})", t)
        wanted = {"len": 1, "abs": 1, "min": 2, "max": 2, "i64": 1, "u64": 1, "u8": 1, "f64": 1, "str": 1, "chr": 1}.get(name)
        if wanted is None:
            self.fail(node, f"`{name}` is not defined")
        base = node.keywords[0].value if [k.arg for k in node.keywords] == ["base"] and (name,) in LIMITS else None
        if len(args) != wanted or node.keywords and not base:
            self.fail(node, f"{name}() takes {wanted} value{'s' if wanted > 1 else ''} here")
        if name == "len":
            value = self.stored(self.expr(args[0]), args[0])
            if value.t[0] not in ("list", "dict", "str", "bytes"):
                self.fail(node, f"{show(value.t)} has no length")
            return Value(f"rt_length({value.c})" if value.t == STR else f"{value.c}.len", I64)
        if name in ("min", "max"):
            a = self.expr(args[0])
            b = self.second(a, args[1], node, a.t)
            if a.t != b.t and isinstance(args[0], ast.Constant):
                a = self.expr(args[0], b.t)
            if a.t != b.t or a.t not in (F64, *LIMITS):
                self.fail(node, f"{name}() needs two numbers of the same type")
            c, sign = self.ctype(a.t), "<" if name == "min" else ">"
            return Value(f"({{ {c} a = {a.c}; {c} b = {b.c}; b {sign} a ? b : a; }})", a.t)
        if name == "chr":
            code = self.coerce(self.expr(args[0], I64), I64, args[0])
            return Value(self.ask(f"rt_chr({code.c}, &err)", "str", ("ValueError",), node), STR)
        if name == "str":
            return self.e_JoinedStr(ast.copy_location(ast.JoinedStr([args[0]]), node), None)
        return self.number(name, args[0], base, node)

    def number(self, name, arg, base, node):
        """i64(x), u64(x), u8(x), f64(x) and abs(x)."""
        value, t, line = self.stored(self.expr(arg), arg), (name,), node.lineno
        if value.t == STR and name != "abs":
            if base is not None and not (isinstance(base, ast.Constant) and base.value in range(2, 37)):
                self.fail(node, "`base` must be a number from 2 to 36")
            if t == F64:
                c = f"rt_read_f64({value.c}, &err)"
            else:
                low, high = LIMITS[t]
                c = f"rt_read_whole({value.c}, {base.value if base else 10}, {high}u, {-low}u, {c_string(name)}, &err)"
            return Value(self.ask(c, SCALARS[t], ("ValueError",), node), t)
        if value.t not in (F64, *LIMITS) or base:
            self.fail(node, f"{name}() needs a number{'' if name == 'abs' else ' or text'}, found {show(value.t)}")
        if name == "abs":
            return Value(f"fabs({value.c})" if value.t == F64 else f"rt_abs({value.c}, {line})" if value.t == I64 else value.c, value.t)
        if t == value.t:
            return Value(value.c, t)
        if t == F64:
            return Value(f"(double)({value.c})", F64)
        if value.t == F64:
            c = f"rt_to_u64({value.c}, {line})" if t == U64 else f"rt_to_i64({value.c}, {line})"
            if t != U8:
                return Value(c, t)
            value = Value(c, I64)
        kinds = SCALARS[value.t], SCALARS[t]
        return Value(f"({{ {kinds[0]} a = {value.c}; {kinds[1]} b = ({kinds[1]})a; "
                     f"if (UNLIKELY(({kinds[0]})b != a || (a < 0) != (b < 0))) rt_misfit({line}, {c_string(name)}); b; }})", t)


def check(source, path=""):
    """All problems, at most one for each function: (line, column where it starts, column where it ends, message).
    Counted from 0, and in the units that editors use, where a character such as an emoji counts as two."""
    module, found, lines = None, [], io.StringIO(source).readlines() + [""]
    try:
        module = Module(source, path)
        module.problems = found
        module.compile(tests=False)
    except CompileError as e:
        found.append(e)
    except (RecursionError, MemoryError):      # from Python's parser or from walking its result
        found.append(module.placed(CompileError(1, "an expression is nested too deeply")))
    result = {}
    for e in found:
        text = f"{Path(e.file.path).name}:{e.line}: {e}" if e.file.asked else str(e)
        while e.file.asked:      # a problem in another file is shown at the import that leads there
            e = module.placed(CompileError(e.file.asked.lineno, text, e.file.asked))
        line = lines[min(e.line, len(lines)) - 1].rstrip()
        raw, at, end = line.encode(), len(line) - len(line.lstrip()), None
        if e.node and e.node.lineno == e.line:      # the main file, so both count from its start
            at, end = e.node.col_offset, e.node.end_col_offset if e.node.end_lineno == e.line else None
        units = lambda part: len(part.decode(errors="ignore").encode("utf-16-le")) // 2
        result.setdefault(e.line, (e.line - 1, units(raw[:at]), units(raw[:end]), text))
    return [result[line] for line in sorted(result)]


def editor(made):
    """Pack the extension the way VS Code installs it. It calls this Python and this file, so make it again if either moves."""
    with zipfile.ZipFile(made, "w", zipfile.ZIP_DEFLATED) as pack:
        for path in sorted(Path(__file__).with_name("editor").iterdir()):
            pack.write(path, f"extension/{path.name}")
        pack.writestr("extension/compiler.json", json.dumps([sys.executable, str(Path(__file__).resolve())]))
        about = json.loads(pack.read("extension/package.json"))
        pack.writestr("[Content_Types].xml", '<?xml version="1.0" encoding="utf-8"?><Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
                      '<Default Extension="json" ContentType="application/json"/><Default Extension="js" ContentType="application/javascript"/>'
                      '<Default Extension="vsixmanifest" ContentType="text/xml"/></Types>')
        pack.writestr("extension.vsixmanifest", '<?xml version="1.0" encoding="utf-8"?>'
                      '<PackageManifest Version="2.0.0" xmlns="http://schemas.microsoft.com/developer/vsx-schema/2011"><Metadata>'
                      f'<Identity Language="en-US" Id="{about["name"]}" Version="{about["version"]}" Publisher="{about["publisher"]}"/>'
                      f'<DisplayName>{about["displayName"]}</DisplayName><Description>{about["description"]}</Description></Metadata>'
                      '<Installation><InstallationTarget Id="Microsoft.VisualStudio.Code"/></Installation><Dependencies/>'
                      '<Assets><Asset Type="Microsoft.VisualStudio.Code.Manifest" Path="extension/package.json"/></Assets></PackageManifest>')


def build_module(source, path, flags=()):
    """Gives the path of the module. Its name must be exactly what this Python looks for."""
    name = Path(path).stem
    if not name.isidentifier() or not name.isascii() or keyword.iskeyword(name):
        raise CompileError(1, f"`{name}` cannot be the name of a module, so rename the file")
    code = Module(source, path, python=name).compile(tests=False)
    made = Path(path).with_name(name + sysconfig.get_config_var("EXT_SUFFIX"))
    link = ["-bundle", "-undefined", "dynamic_lookup"] if sys.platform == "darwin" else ["-shared", "-fPIC"]
    with tempfile.TemporaryDirectory(dir=made.parent) as folder:
        subprocess.run([*CLANG, *link, f"-I{sysconfig.get_path('include')}", *flags, "-x", "c", "-", "-o", f"{folder}/module", "-lm"], input=code, text=True, check=True)
        os.replace(f"{folder}/module", made)      # a running Python may still use the old file
    return made


def build(source, path, exe, tests=False, flags=()):
    code = Module(source, path).compile(tests)
    subprocess.run([*CLANG, *flags, "-x", "c", "-", "-o", str(exe), "-lm"], input=code, text=True, check=True)


def main(args):
    command, count = args[0] if args else "", len(args)
    if command == "check" and count < 3:
        return print(json.dumps(check(sys.stdin.buffer.read().decode(errors="replace").replace("\r\n", "\n"), *args[1:])))
    if args == ["editor"]:
        editor("tiny.vsix")
        return print("tiny.vsix")
    if not (command == "run" and count > 1 or command in ("test", "c", "module") and count == 2 or command == "build" and count == 3):
        sys.exit(__doc__)
    path = args[1]
    try:
        source = Path(path).read_text(encoding="utf-8")
        if command == "c":
            print(Module(source, path).compile(tests=False))
        elif command == "build":
            build(source, path, args[2])
        elif command == "module":
            print(build_module(source, path))
        else:
            with tempfile.TemporaryDirectory() as folder:
                build(source, path, Path(folder) / "program", tests=command == "test")
                sys.exit(subprocess.run([Path(folder) / "program", *args[2:]]).returncode)
    except CompileError as e:
        sys.exit(f"{e.file.path if e.file else path}:{e.line}: {e}")
    except (OSError, UnicodeDecodeError) as e:
        sys.exit(f"{path}: {e}")
    except KeyboardInterrupt:      # the usual way to stop a server
        sys.exit(130)


if __name__ == "__main__":
    main(sys.argv[1:])

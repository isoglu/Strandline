"""Tests the whole tool in a home folder of its own: python3 test.py. Needs Python 3.12 or newer, and clang."""
import fcntl
import os
import shutil
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE / "compiler"))
import tiny

SANITIZE = ["-O0", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]


def test_strandline():
    """The whole tool in a home folder of its own."""
    with tempfile.TemporaryDirectory() as folder:
        home = Path(folder).resolve()
        project, data = home / "Projects", home / ".strandline"

        def strandline(*args, code=0, shell=(), cwd=None):
            got = subprocess.run([*shell, HERE / "strandline", *map(str, args)], cwd=cwd, env={**os.environ, "PATH": "/usr/bin:/bin", "HOME": str(home), "STRANDLINE": str(data)}, capture_output=True, text=True)
            assert got.returncode == code, (args, got.returncode, got.stdout, got.stderr)
            return got.stdout + got.stderr

        def write(name, size, age=7200):
            path = project / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(os.urandom(size))
            os.utime(path, (time.time() - age,) * 2)
            return path

        assert "no folder to watch yet" in strandline("look", code=2) and "no folder" in strandline("changes", code=2) and "none taken" in strandline("who")
        (home / "work").mkdir(), strandline("add", home / "work")
        assert "First look" in strandline("look")      # a new user without ~/Projects
        shutil.rmtree(data)

        for i in range(30):
            write(f"films/old/{i}.mov", 50_000 + 5000 * i)
        write("films/render/one.mov", 3_000_000), write("films/render/two ü.mov", 2_000_000), write("notes/a.md", 10), write("shut/in/secret.md", 10)
        write("odd/line\nbreak.txt", 10), write("odd/came.txt", 10)
        same = write("cuts/same.mov", 10)
        assert "First look" in strandline("look") and "37 files" not in strandline("look")
        assert strandline("changes").endswith("\n  none\n")
        (project / "films/render/one.mov").unlink()                                          # gone
        (project / "films/render/two ü.mov").rename(project / "notes/two ü.mov")             # moved
        write("films/new/big one.mov", 9_000_000), write("notes/a.md", 20_000, 60)           # new and changed
        (project / "shut/in").chmod(0)                                                       # only out of sight
        write("films/new/short.tmp", 100), os.utime(same)
        strandline("look")
        (project / "films/new/short.tmp").unlink()                                           # came and went
        text = strandline("changes", 5)
        (project / "shut/in").chmod(0o700)
        rows = {line.split()[-1]: line.split()[:-1] for line in text.split("\n") if "~/Projects/" in line and "  folder" not in line}
        assert rows["~/Projects/films/new"] == ["9.0", "MB", "1", "0", "0"] and rows["~/Projects/films/render"] == ["-5.0", "MB", "0", "2", "0"], text
        assert rows["~/Projects/cuts"] == ["0", "kB", "0", "0", "1"], text
        assert rows["~/Projects/notes"] == ["2.0", "MB", "1", "0", "1"] and "secret" not in text and "short.tmp" not in text and "odd" not in text, text
        assert "1 of the 2 files that are gone seem to have moved" in text and "Gone, largest first\n      3.0 MB  ~/Projects/films/render/one.mov\n\nNew" in text, text
        assert strandline("changes", 5) == text      # looking twice changes nothing, and the folder that was shut is back
        assert "Changes in the last 0 minutes" in text

        # Several at once: each change is noted once.
        write("films/new/later.mov", 1_000_000)
        with ThreadPoolExecutor(6) as pool, open(data / "lock") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            looks = [pool.submit(strandline, "look") for _ in range(6)]
            time.sleep(1)
            assert not any(look.done() for look in looks)      # they wait for their turn
            fcntl.flock(lock, fcntl.LOCK_UN)
            [look.result() for look in looks]
        pages = [p.read_text() for p in sorted((data / "diary").iterdir())]
        assert sum(page.count("later.mov") for page in pages) == 1 and all(p.stat().st_mode & 0o077 == 0 for p in data.rglob("*"))

        big = strandline("big", project / "films").split("\n")
        assert big[0].endswith("in ~/Projects/films") and [line.split()[2] for line in big[2:4]] == ["new/", "old/"] and big[2].count("#") == 30, big

        # Nothing speaks against deleting the old films, until somebody uses them.
        old = project / "films/old"
        assert "No sign of use" in strandline("check", old)
        ask = ("/bin/sh", "-c", '"$0" "$@"; exit $?')      # a shell that works in the folder, as an AI does
        assert "No sign of use" in strandline("check", ".", shell=ask, cwd=old)
        with open(old / "3.mov") as film, subprocess.Popen(["sleep", "60"], stdin=film) as user:
            assert "sleep has something in here open (1 process), such as ~/Projects/films/old/3.mov" in strandline("check", old, code=1)
            assert "sleep has something" in strandline("check", ".", shell=ask, cwd=old, code=1)
            assert "No sign" in strandline("check", project / "odd")
            user.kill()
        assert "a single file" in strandline("check", old / "3.mov")
        strandline("sit", "claude films", old, "cutting", "the trailer")
        assert "claude films" in strandline("who") and "cutting the trailer, 0 minutes ago" in strandline("who")
        for path in (old, project / "films", old / "3.mov"):
            assert "seat: claude films" in strandline("check", path, code=1)
        assert "seat" not in strandline("check", project / "odd")
        assert "already has a seat" in strandline("sit", "claude films", project / "odd", "something else", code=1)
        strandline("sit", "claude films", old, "cutting the ending")
        assert "cutting the ending" in strandline("who") and "trailer" not in strandline("who")
        strandline("leave", "claude films")
        assert "none taken" in strandline("who") and "No sign" in strandline("check", old)
        os.utime(old / "5.mov")
        assert "files changed in the last hour: 1\n" in strandline("check", old, code=1)
        assert "changed in the last hour\nIn use" in strandline("check", old / "5.mov", code=1) and "No sign" in strandline("check", old / "6.mov")
        (project / "shut/in").chmod(0)
        assert "could not be read" in strandline("check", project / "shut", code=1)
        (project / "shut/in").chmod(0o700)
        for wrong, code in ((("sit", "../x", old, "note"), 1), (("leave", "nobody"), 1), (("check", "/no/such/thing"), 2), ((), 2), (("changes", "x"), 1), (("nope",), 2)):
            assert strandline(*wrong, code=code), wrong
        # Copies: by contents, not by name. Working copies of one Git project share documents on purpose.
        for name, text in {"site/a.md": "one", "site/b.md": "two", "site/same as a.txt": "one", "site-wt/a.md": "one", "site-wt/b.md": "two", "site-wt/only here.md": "three", "site/shared.md": "five", "site-wt/shared.md": "five",
                           "films ü/x/notes.MD": "two", "films ü/x/deep/er/four.md": "four", "films ü/x/five.md": "four", "site/empty.md": "", "films ü/empty.md": "",
                           "site/node_modules/p/a.md": "one", "site/a.py": "one", "site/none": "one", "films ü/x/fourx.md": "4our", "site/.git/HEAD": "ref", "site/.git/a.md": "one"}.items():
            (project / name).parent.mkdir(parents=True, exist_ok=True), (project / name).write_text(text)
        (project / "site-wt/.git").write_text(f"gitdir: {project}/site/.git/worktrees/site-wt\n")
        (project / "films ü/link.md").symlink_to(project / "site/a.md")
        text = strandline("copies", project, project / "site")
        assert text.startswith("16 documents with 9 different contents. Exact copies: 6, which take 25 kB.\nCould not be read, so missing here: 1\n"), text      # the one with a line break in its name
        rows = [" ".join(line.split()) for line in text.split("\n")]
        assert [row for row in rows if row[:1].isdigit() and "~/" in row and " of them " not in row] == ["4 1 2 ~/Projects/films ü/x", "4 1 2 ~/Projects/site", "4 1 0 ~/Projects/site-wt"], text
        assert "1 of them in ~/Projects/films ü/x" in rows and "~/Projects/site-wt of ~/Projects/site" in rows, text
        listed = (data / "copies.txt").read_text()
        assert listed.count(" times, 4 kB each") == 3 and "only here" not in listed and "shared" not in listed and "node_modules" not in listed and f"2 times, 4 kB each\n  {project}/films ü/x/deep/er/four.md\n  {project}/films ü/x/five.md\n" in listed, listed
        assert "Exact copies: 0" in strandline("copies", project / "notes") and strandline("copies", "/no/such/thing", code=2)

        for name, count in (("disk", 3), ("seats", 1), ("copies", 3)):
            source = HERE / f"src/{name}.tiny"
            tiny.build(source.read_text(), source, home / name, tests=True, flags=SANITIZE)
            assert subprocess.run([home / name], capture_output=True, text=True).stdout == f"{count} tests passed\n"
        strandline("add", old), strandline("add", old)
        assert (data / "folders").read_text() == f"{project}\n{old}\n"


def test_c_is_up_to_date():
    """strandline.c comes from src. Each Python knows a few more letters than the one before, so only one of them makes the same file."""
    if sys.version_info[:2] == (3, 14):
        made = subprocess.run([sys.executable, "compiler/tiny.py", "c", "src/main.tiny"], cwd=HERE, capture_output=True, text=True, check=True).stdout
        assert made == (HERE / "strandline.c").read_text(), "run: python3.14 compiler/tiny.py c src/main.tiny > strandline.c"


if __name__ == "__main__":
    for name, test in list(globals().items()):
        if name.startswith("test_"):
            test()
            print(name, "ok")

// Pasted in front of every compiled program. User names always end in `_`, so nothing here can clash with them.
#define _GNU_SOURCE
#ifdef MODULE      // a module for Python instead of a program
#include <Python.h>
#include <setjmp.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#ifdef __APPLE__
#include <CommonCrypto/CommonDigest.h>
#include <sys/attr.h>
#include <sys/vnode.h>
#endif
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#define STOP __attribute__((cold, noinline, noreturn)) static void

#ifdef MODULE
// Where to go when a function must stop. The Python error is already set then.
// shortcut: what the function had allocated stays allocated, free it on the way if stopping is ever a normal event
static _Thread_local jmp_buf *rt_back;
static bool rt_guard(void (*run)(void *), void *call) {
    jmp_buf here, *before = rt_back;      // printing can run Python code, which can call this module again
    rt_back = &here;
    if (_setjmp(here)) return rt_back = before, false;
    run(call);
    rt_back = before;
    return true;
}
#endif

// A line also tells the file: line 7 of the second one is 1000007. From NO_LINE on it is code of the compiler itself.
#define NO_LINE 1000000000
STOP rt_stop(int line, const char *format, ...) {
    va_list args;
    va_start(args, format);
#ifdef MODULE
    if (rt_back) {
        char text[500];
        int n = line < NO_LINE ? snprintf(text, 200, "%.150s:%d: ", rt_files[line / 1000000], line % 1000000) : 0;
        vsnprintf(text + n, sizeof text - (size_t)n, format, args);
        PyObject *message = PyUnicode_DecodeUTF8(text, (Py_ssize_t)strlen(text), "replace");
        if (message) PyErr_SetObject(PyExc_RuntimeError, message), Py_DECREF(message);
        _longjmp(*rt_back, 1);
    }
#endif
    fflush(stdout);
    if (line < NO_LINE) fprintf(stderr, "%s:%d: ", rt_files[line / 1000000], line % 1000000);
    else fprintf(stderr, "%s: ", rt_files[0]);
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    exit(1);
}
STOP rt_overflow(int line) { rt_stop(line, "number too large for i64"); }
STOP rt_misfit(int line, const char *type) { rt_stop(line, "number does not fit in %s", type); }
STOP rt_range(int line, int64_t i, int64_t len) {
    rt_stop(line, "index %" PRId64 " is outside a list of length %" PRId64, i, len);
}

#define CHECKED(name, builtin)                                         \
    static inline int64_t name(int64_t a, int64_t b, int line) {       \
        int64_t r;                                                     \
        if (UNLIKELY(builtin(a, b, &r))) rt_overflow(line);            \
        return r;                                                      \
    }
CHECKED(rt_add, __builtin_add_overflow)
CHECKED(rt_sub, __builtin_sub_overflow)
CHECKED(rt_mul, __builtin_mul_overflow)

#define UNSIGNED(suffix, T)                                                                                   \
    static inline T rt_add##suffix(T a, T b, int line) {                                                      \
        T r; if (UNLIKELY(__builtin_add_overflow(a, b, &r))) rt_misfit(line, #T); return r;                   \
    }                                                                                                         \
    static inline T rt_sub##suffix(T a, T b, int line) {                                                      \
        T r; if (UNLIKELY(__builtin_sub_overflow(a, b, &r))) rt_misfit(line, #T); return r;                   \
    }                                                                                                         \
    static inline T rt_mul##suffix(T a, T b, int line) {                                                      \
        T r; if (UNLIKELY(__builtin_mul_overflow(a, b, &r))) rt_misfit(line, #T); return r;                   \
    }                                                                                                         \
    static inline T rt_floordiv##suffix(T a, T b, int line) {                                                 \
        if (UNLIKELY(b == 0)) rt_stop(line, "division by zero"); return a / b;                                \
    }                                                                                                         \
    static inline T rt_mod##suffix(T a, T b, int line) {                                                      \
        if (UNLIKELY(b == 0)) rt_stop(line, "division by zero"); return a % b;                                \
    }
typedef uint64_t u64;
typedef uint8_t u8;
UNSIGNED(_u64, u64)
UNSIGNED(_u8, u8)

// Python rounds division towards minus infinity, C towards zero.
static inline int64_t rt_floordiv(int64_t a, int64_t b, int line) {
    if (UNLIKELY(b == 0)) rt_stop(line, "division by zero");
    if (UNLIKELY(b == -1)) return rt_sub(0, a, line);
    return a / b - (a % b != 0 && (a < 0) != (b < 0));
}
static inline int64_t rt_mod(int64_t a, int64_t b, int line) {
    if (UNLIKELY(b == 0)) rt_stop(line, "division by zero");
    if (UNLIKELY(b == -1)) return 0;
    int64_t r = a % b;
    return r != 0 && (r < 0) != (b < 0) ? r + b : r;
}
static inline int64_t rt_abs(int64_t a, int line) { return a < 0 ? rt_sub(0, a, line) : a; }
static inline int64_t rt_to_i64(double x, int line) {
    if (UNLIKELY(!(x >= -9223372036854775808.0 && x < 9223372036854775808.0))) rt_overflow(line);
    return (int64_t)x;
}

static inline uint64_t rt_to_u64(double x, int line) {
    if (UNLIKELY(!(x > -1.0 && x < 18446744073709551616.0))) rt_misfit(line, "u64");
    return (uint64_t)x;
}

static inline int64_t rt_step(int64_t step, int line) {
    if (UNLIKELY(step == 0)) rt_stop(line, "range() step is zero");
    return step;
}
static inline int64_t rt_next(int64_t i, int64_t step) {
    int64_t r;
    return __builtin_add_overflow(i, step, &r) ? (step > 0 ? INT64_MAX : INT64_MIN) : r;
}
static inline int64_t rt_clamp(int64_t i, int64_t len) {
    if (i < 0) i += len;
    return i < 0 ? 0 : i > len ? len : i;
}

static void *rt_resize(void *data, int64_t count, size_t size) {
    size_t bytes;
    if (count == 0) return data;
    if (__builtin_mul_overflow((size_t)count, size, &bytes) || !(data = realloc(data, bytes))) rt_stop(NO_LINE, "out of memory");
    return data;
}

// --- text ---

static inline uint64_t rt_word(const uint8_t *p, int64_t n) {      // up to 8 bytes
    uint64_t w = 0;
    uint32_t a, b;
    if (n == 8) memcpy(&w, p, 8);
    else if (n >= 4) memcpy(&a, p, 4), memcpy(&b, p + n - 4, 4), w = (uint64_t)a << 32 | b;
    else if (n > 0) w = (uint64_t)p[0] << 16 | (uint64_t)p[n / 2] << 8 | p[n - 1];
    return w;
}
// The first byte that is below `low` or not ASCII, or a place before it with fewer than 8 bytes left. Looks at 8 at a time.
static inline const uint8_t *rt_skip(const uint8_t *p, const uint8_t *end, uint8_t low) {
    const uint64_t ones = 0x0101010101010101u;
    for (; end - p >= 8; p += 8) {
        uint64_t w = rt_word(p, 8), found = (w | (w - ones * low)) & ones << 7;
        if (found) return p + __builtin_ctzll(found) / 8;
    }
    return p;
}

typedef struct { int64_t refs, cap; } rt_block;      // `cap` bytes follow it
// Text and bytes share their memory. Without a block they are part of the program itself.
#ifdef TASKS      // only programs with tasks pay for counting that several threads can do at once
#define RT_COUNT(refs, by) __atomic_add_fetch(&(refs), by, __ATOMIC_ACQ_REL)
#define RT_ALONE(refs) (__atomic_load_n(&(refs), __ATOMIC_ACQUIRE) == 1)
#define RT_LOCAL _Thread_local
#else
#define RT_COUNT(refs, by) ((refs) += (by))
#define RT_ALONE(refs) ((refs) == 1)
#define RT_LOCAL
#endif
typedef struct { const uint8_t *data; int64_t len; rt_block *block; } str;
typedef str bytes;
#define RT_BYTES(block) ((uint8_t *)((block) + 1))
#define RT_SPACE ((str){NULL, -1, NULL})      // "any white space", where characters or a separator are expected

static inline str str$clone(const str *s) {
    if (s->block) RT_COUNT(s->block->refs, 1);
    return *s;
}
static inline void str$drop(str *s) {
    if (s->block && RT_COUNT(s->block->refs, -1) == 0) free(s->block);
    *s = (str){0};
}
static inline str *str$set(str *p, str v) { str$drop(p); *p = v; return p; }
static inline str str$take(str *p) { str v = *p; *p = (str){0}; return v; }
#define bytes$clone str$clone
#define bytes$drop str$drop
#define bytes$set str$set
#define bytes$take str$take
#define rt_same(p) (*(p))      // clone and drop for types without memory
#define rt_keep(p) ((void)0)

typedef struct { rt_block *block; int64_t len; } rt_text;      // text that is still being written
static uint8_t *rt_room(rt_text *t, int64_t more) {            // where the next `more` bytes go
    int64_t need = t->len + more;
    if (UNLIKELY(!t->block || need > t->block->cap)) {
        int64_t cap = t->block ? need * 2 : need;
        t->block = rt_resize(t->block, (int64_t)sizeof(rt_block) + cap, 1);
        *t->block = (rt_block){1, cap};
    }
    uint8_t *at = RT_BYTES(t->block) + t->len;
    t->len = need;
    return at;
}
static inline void rt_put(rt_text *t, str s) { if (s.len) memcpy(rt_room(t, s.len), s.data, (size_t)s.len); }
static void rt_put_c(rt_text *t, const char *s) { rt_put(t, (str){(const uint8_t *)s, (int64_t)strlen(s), NULL}); }
static str rt_finish(rt_text *t) { return t->block ? (str){RT_BYTES(t->block), t->len, t->block} : (str){0}; }
static RT_LOCAL rt_text rt_out;
#ifdef MODULE
static void rt_print(rt_text *t, FILE *to) {      // to wherever Python prints, such as a notebook
    PyObject *text = PyUnicode_DecodeUTF8((char *)RT_BYTES(t->block), t->len, "replace");
    PyObject *file = PySys_GetObject(to == stdout ? "stdout" : "stderr");
    if (text && file && file != Py_None) Py_INCREF(file), PyFile_WriteObject(text, file, Py_PRINT_RAW), Py_DECREF(file);
    Py_XDECREF(text);
    if (PyErr_Occurred()) _longjmp(*rt_back, 1);
}
#else
static void rt_print(rt_text *t, FILE *to) { fwrite(RT_BYTES(t->block), 1, (size_t)t->len, to); }
#endif

static uint32_t rt_next_char(const uint8_t **p) {
    const uint8_t *s = *p;
    uint32_t c = *s;
    int n = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    if (n > 1) c &= 0x7F >> n;
    for (int i = 1; i < n; i++) c = c << 6 | (s[i] & 0x3F);
    *p = s + n;
    return c;
}
static void rt_put_char(rt_text *t, uint32_t c) {
    int n = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
    uint8_t *at = rt_room(t, n);
    for (int i = n - 1; i > 0; i--, c >>= 6) at[i] = 0x80 | (c & 0x3F);
    at[0] = n == 1 ? c : (0xF00 >> n & 0xFF) | c;
}
static bool rt_is_utf8(const uint8_t *p, int64_t len) {
    for (const uint8_t *end = p + len; p < end;) {
        if (*p < 0x80) { p++; continue; }
        int n = *p >= 0xC2 && *p < 0xE0 ? 2 : *p >= 0xE0 && *p < 0xF0 ? 3 : *p >= 0xF0 && *p < 0xF5 ? 4 : 0;
        if (!n || end - p < n) return false;
        for (int i = 1; i < n; i++) if ((p[i] & 0xC0) != 0x80) return false;
        uint32_t c = rt_next_char(&p);
        if (n == 3 && (c < 0x800 || (c >= 0xD800 && c < 0xE000))) return false;
        if (n == 4 && (c < 0x10000 || c > 0x10FFFF)) return false;
    }
    return true;
}
// shortcut: counts from the start every time, remember which texts are plain ASCII if this shows up in a profile
static int64_t rt_length(str s) {
    int64_t n = 0;
    for (int64_t i = 0; i < s.len; i++) n += (s.data[i] & 0xC0) != 0x80;
    return n;
}
static int64_t rt_offset(str s, int64_t chars) {      // where character number `chars` starts
    int64_t i = 0;
    while (chars > 0) { i++; while (i < s.len && (s.data[i] & 0xC0) == 0x80) i++; chars--; }
    return i;
}
static inline str rt_part(str s, int64_t from, int64_t len) {      // borrowed, see rt_share
    return len > 0 ? (str){s.data + from, len, s.block} : (str){0};
}
static inline str rt_share(str s) { return str$clone(&s); }
static str bytes$slice(str s, int64_t low, int64_t high) {
    low = rt_clamp(low, s.len), high = rt_clamp(high, s.len);
    return rt_share(rt_part(s, low, high - low));
}
static str str$slice(str s, int64_t low, int64_t high) {
    int64_t n = rt_length(s);
    if (n == s.len) return bytes$slice(s, low, high);
    low = rt_clamp(low, n), high = rt_clamp(high, n);
    if (low >= high) return (str){0};
    int64_t from = rt_offset(s, low);
    return rt_share(rt_part(s, from, rt_offset(rt_part(s, from, s.len - from), high - low)));
}
static str str$at(str s, int64_t i, int line) {
    int64_t n = rt_length(s);
    if (UNLIKELY(i < 0 || i >= n)) rt_stop(line, "index %" PRId64 " is outside a text of length %" PRId64, i, n);
    return str$slice(s, i, i + 1);
}
static str str$end(str s, int64_t back, int line) { return str$at(s, rt_length(s) - back, line); }
static inline uint8_t bytes$at(str s, int64_t i, int line) {
    if (UNLIKELY(i < 0 || i >= s.len)) rt_range(line, i, s.len);
    return s.data[i];
}
static inline uint8_t bytes$end(str s, int64_t back, int line) { return bytes$at(s, s.len - back, line); }

static str rt_concat(str a, str b) {
    rt_text t = {0};
    rt_room(&t, a.len + b.len), t.len = 0;
    rt_put(&t, a), rt_put(&t, b);
    return rt_finish(&t);
}
static str rt_compact(str s) { return rt_concat(s, (str){0}); }
static void rt_extend(str *s, str more) {      // s += more, in place if nothing else uses the memory of s
    rt_text t = {0};
    if (s->block && RT_ALONE(s->block->refs) && s->data == RT_BYTES(s->block)) {
        bool inside = more.block == s->block;
        t = (rt_text){s->block, s->len};
        uint8_t *at = rt_room(&t, more.len);
        memmove(at, inside ? RT_BYTES(t.block) : more.data, (size_t)more.len);
        *s = rt_finish(&t);
        return;
    }
    rt_put(&t, *s), rt_put(&t, more);
    str$set(s, rt_finish(&t));
}
static str rt_repeat(str s, int64_t n) {
    rt_text t = {0};
    if (n <= 0 || s.len == 0) return (str){0};
    uint8_t *at = rt_room(&t, s.len * n);
    for (int64_t i = 0; i < n; i++) memcpy(at + i * s.len, s.data, (size_t)s.len);
    return rt_finish(&t);
}
static const uint8_t *rt_find(str s, str part) {
    if (part.len == 0) return s.data ? s.data : (const uint8_t *)"";
    if (s.len < part.len) return NULL;
    return part.len == 1 ? memchr(s.data, part.data[0], (size_t)s.len) : memmem(s.data, (size_t)s.len, part.data, (size_t)part.len);
}
static inline bool rt_has_byte(str s, uint8_t c) { return s.len && memchr(s.data, c, (size_t)s.len); }
static bool rt_startswith(str s, str part) { return s.len >= part.len && !memcmp(s.data, part.data, (size_t)part.len); }
static bool rt_endswith(str s, str part) {
    return s.len >= part.len && !memcmp(s.data + s.len - part.len, part.data, (size_t)part.len);
}

static inline bool rt_in_set(uint32_t c, str set) {
    if (set.len < 0)
        return (c <= ' ' || c >= 0x85) && (c == ' ' || (c >= 9 && c <= 13) || (c >= 0x1C && c <= 0x1F) || c == 0x85 || c == 0xA0 || c == 0x1680
            || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000);
    for (const uint8_t *p = set.data, *end = p + set.len; p < end;) if (rt_next_char(&p) == c) return true;
    return false;
}
static str rt_trim(str s, str set) {      // borrowed
    const uint8_t *p = s.data, *end = p + s.len;
    while (p < end) {
        const uint8_t *next = p;
        if (!rt_in_set(rt_next_char(&next), set)) break;
        p = next;
    }
    while (p < end) {
        const uint8_t *last = end - 1;
        while ((*last & 0xC0) == 0x80) last--;
        const uint8_t *next = last;
        if (!rt_in_set(rt_next_char(&next), set)) break;
        end = last;
    }
    return rt_part(s, p - s.data, end - p);
}
static str rt_strip(str s, str set) { return rt_share(rt_trim(s, set)); }
// `map` lists every other character that changes, sorted, with the one or two characters it becomes.
// shortcut: a capital sigma at the end of a word becomes the normal small one, add the rule if Greek text matters
static str rt_lower(str s, const uint32_t (*map)[3], int count) {
    rt_text t = {0};
    rt_room(&t, s.len), t.len = 0;
    for (const uint8_t *p = s.data, *end = p + s.len; p < end;) {
        int64_t n = rt_skip(p, end, 0) - p;      // plain ASCII from here on
        while (p + n < end && p[n] < 0x80) n++;
        uint8_t *restrict to = rt_room(&t, n);
        for (int64_t i = 0; i < n; i++) to[i] = p[i] + (p[i] >= 'A' && p[i] <= 'Z') * 32;
        if ((p += n) == end) break;
        uint32_t c = rt_next_char(&p);
        int low = 0, high = count;
        while (low < high) { int mid = (low + high) / 2; if (map[mid][0] < c) low = mid + 1; else high = mid; }
        if (low == count || map[low][0] != c) { rt_put_char(&t, c); continue; }
        rt_put_char(&t, map[low][1]);
        if (map[low][2]) rt_put_char(&t, map[low][2]);
    }
    return rt_finish(&t);
}

// --- comparing, hashing and writing values ---

// $cmp gives -1, 0 or 1, and 2 when neither is smaller, as with nan.
#define NUMBER(T)                                                                                  \
    static inline bool T##$eq(T a, T b) { return a == b; }                                         \
    static inline int T##$cmp(T a, T b) { return a < b ? -1 : a > b ? 1 : a == b ? 0 : 2; }
static uint64_t rt_seed;      // different in every run, so that nobody can prepare keys that all collide
static inline uint64_t rt_mix(uint64_t a, uint64_t b) {
    unsigned __int128 r = (unsigned __int128)a * b;
    return (uint64_t)r ^ (uint64_t)(r >> 64);
}
#define RT_ODD 0x9E3779B97F4A7C15u
#define WHOLE(T) static inline uint64_t T##$hash(T a) { return rt_mix((uint64_t)a ^ rt_seed, RT_ODD); }
NUMBER(int64_t) WHOLE(int64_t)
NUMBER(uint64_t) WHOLE(uint64_t)
NUMBER(uint8_t) WHOLE(uint8_t)
NUMBER(bool) WHOLE(bool)
NUMBER(double)
static inline bool str$eq(str a, str b) {
    int64_t n = a.len;
    if (n != b.len) return false;
    if (n > 16) return !memcmp(a.data, b.data, (size_t)n);      // most keys are short, and a call costs more than they do
    if (n > 8 && rt_word(a.data, 8) != rt_word(b.data, 8)) return false;
    return n > 8 ? rt_word(a.data + n - 8, 8) == rt_word(b.data + n - 8, 8) : rt_word(a.data, n) == rt_word(b.data, n);
}
static int str$cmp(str a, str b) {
    int c = memcmp(a.data, b.data, (size_t)(a.len < b.len ? a.len : b.len));
    return c ? (c > 0) - (c < 0) : (a.len > b.len) - (a.len < b.len);
}
static inline uint64_t str$hash(str s) {
    uint64_t h = rt_seed ^ (uint64_t)s.len;
    const uint8_t *p = s.data;
    int64_t n = s.len;
    for (; n > 8; p += 8, n -= 8) h = rt_mix(h ^ rt_word(p, 8), RT_ODD);
    return rt_mix(h ^ rt_word(p, n), 0xD6E8FEB86659FD93u);
}
#define bytes$eq str$eq
#define bytes$cmp str$cmp
#define bytes$hash str$hash

static void bool$show(rt_text *t, bool x) { rt_put_c(t, x ? "True" : "False"); }
static void uint64_t$show(rt_text *t, uint64_t x) {
    uint8_t digits[20];
    int n = 20;
    do digits[--n] = '0' + x % 10; while (x /= 10);
    memcpy(rt_room(t, 20 - n), digits + n, (size_t)(20 - n));
}
static void uint8_t$show(rt_text *t, uint8_t x) { uint64_t$show(t, x); }
static void int64_t$show(rt_text *t, int64_t x) {
    if (x < 0) *rt_room(t, 1) = '-';
    uint64_t$show(t, x < 0 ? -(uint64_t)x : (uint64_t)x);
}
static void rt_put_fixed(rt_text *t, double x, int decimals) {
    int n = snprintf(NULL, 0, "%.*f", decimals, x);
    snprintf((char *)rt_room(t, n + 1), (size_t)n + 1, "%.*f", decimals, x);
    t->len--;
}
// The shortest text that reads back as the same number, laid out as Python does.
static void double$show(rt_text *t, double x) {
    char text[40];
    int digits = 1;
    if (!isfinite(x)) { rt_put_c(t, isnan(x) ? "nan" : x < 0 ? "-inf" : "inf"); return; }
    for (;; digits++) {
        snprintf(text, sizeof text, "%.*e", digits - 1, x);
        if (digits == 17 || strtod(text, NULL) == x) break;
    }
    int exponent = atoi(strchr(text, 'e') + 1), decimals = digits - 1 - exponent;
    if (exponent >= -4 && exponent < 16) rt_put_fixed(t, x, decimals > 1 ? decimals : 1);
    else rt_put_c(t, text);
}
// shortcut: Python also escapes rare invisible characters beyond Latin-1, add its table if output must match there
static void rt_show(rt_text *t, str s, bool text) {
    char quote = rt_has_byte(s, '\'') && !rt_has_byte(s, '"') ? '"' : '\'', code[8];
    if (!text) rt_put_c(t, "b");
    *rt_room(t, 1) = (uint8_t)quote;
    for (const uint8_t *p = s.data, *end = p + s.len; p < end;) {
        uint32_t c = text ? rt_next_char(&p) : *p++;
        const char *escape = c == '\n' ? "\\n" : c == '\r' ? "\\r" : c == '\t' ? "\\t" : c == '\\' ? "\\\\" : NULL;
        if (escape) rt_put_c(t, escape);
        else if (c == (uint32_t)quote) *rt_room(t, 1) = '\\', *rt_room(t, 1) = (uint8_t)quote;
        else if (c < 32 || (c >= 127 && (!text || c <= 0xA0 || c == 0xAD))) snprintf(code, sizeof code, "\\x%02x", c), rt_put_c(t, code);
        else if (c > 255 && rt_in_set(c, RT_SPACE)) snprintf(code, sizeof code, "\\u%04x", c), rt_put_c(t, code);
        else rt_put_char(t, c);
    }
    *rt_room(t, 1) = (uint8_t)quote;
}
static void str$show(rt_text *t, str s) { rt_show(t, s, true); }
static void bytes$show(rt_text *t, str s) { rt_show(t, s, false); }
static void rt_pad(rt_text *t, int64_t from, int64_t width, bool right) {      // everything written since `from`
    int64_t size = t->len - from, missing = width - rt_length((str){RT_BYTES(t->block) + from, size, NULL});
    if (missing <= 0) return;
    rt_room(t, missing);
    uint8_t *at = RT_BYTES(t->block) + from;
    if (right) memmove(at + missing, at, (size_t)size);
    memset(right ? at : at + size, ' ', (size_t)missing);
}
#ifdef MODULE
STOP rt_leave(int64_t code) {
    PyObject *number = PyLong_FromLongLong(code);
    if (number) PyErr_SetObject(PyExc_SystemExit, number), Py_DECREF(number);
    _longjmp(*rt_back, 1);
}
STOP rt_exit(str message) {
    PyObject *text = PyUnicode_DecodeUTF8((char *)message.data, message.len, NULL);
    if (text) PyErr_SetObject(PyExc_SystemExit, text), Py_DECREF(text);
    _longjmp(*rt_back, 1);
}
#else
STOP rt_leave(int64_t code) { exit((int)code); }
STOP rt_exit(str message) {
    fflush(stdout);
    fwrite(message.data, 1, (size_t)message.len, stderr);
    fputc('\n', stderr);
    exit(1);
}
#endif

// --- errors ---

typedef struct { int kind; void *value; } rt_error;      // kind 0: no error
enum { RT_VALUE_ERROR = 1, RT_IO_ERROR = 2 };            // both hold one text, their message
static void *rt_box(const void *value, size_t size) { return memcpy(rt_resize(NULL, 1, size), value, size); }
__attribute__((cold)) static void rt_fail(rt_error *e, int kind, rt_text *message) {
    str text = rt_finish(message);
    *e = (rt_error){kind, rt_box(&text, sizeof text)};
}
__attribute__((cold)) static void rt_invalid(rt_error *e, str s, const char *type) {
    rt_text t = {0};
    str$show(&t, s), rt_put_c(&t, " is not a valid "), rt_put_c(&t, type);
    rt_fail(e, RT_VALUE_ERROR, &t);
}
// Numbers as Python reads them: spaces around them, one sign, and single underscores between digits.
// shortcut: only the digits 0-9, not those of other scripts, add them if someone needs that
static uint64_t rt_read_whole(str s, int base, uint64_t most, uint64_t least, const char *type, rt_error *e) {
    uint64_t n = 0;
    int64_t plain = 0;
    if (base == 10 && s.len < 19) for (; plain < s.len && s.data[plain] >= '0' && s.data[plain] <= '9'; plain++) n = n * 10 + s.data[plain] - '0';
    if (plain && plain == s.len && n <= most) return n;      // the usual case, and everything else below
    n = 0;
    str t = rt_trim(s, RT_SPACE);
    const uint8_t *p = t.data, *end = p + t.len;
    bool minus = false, digit = false, ok = true;
    if (p < end && (*p == '+' || *p == '-')) minus = *p++ == '-';
    if (end - p > 2 && *p == '0' && (p[1] | 32) == (base == 16 ? 'x' : base == 8 ? 'o' : base == 2 ? 'b' : 0)) p += 2;
    for (; ok && p < end; p++) {
        if (*p == '_' && digit) { digit = false; continue; }
        int c = *p | 32, d = *p >= '0' && *p <= '9' ? *p - '0' : c >= 'a' && c <= 'z' ? c - 'a' + 10 : 99;
        ok = d < base && !__builtin_mul_overflow(n, (uint64_t)base, &n) && !__builtin_add_overflow(n, (uint64_t)d, &n);
        digit = true;
    }
    if (!ok || !digit || n > (minus ? least : most)) rt_invalid(e, s, type);
    return minus ? -n : n;
}
static double rt_read_f64(str s, rt_error *e) {
    str t = rt_trim(s, RT_SPACE);
    char small[64], *text = t.len < 64 ? small : rt_resize(NULL, t.len + 1, 1);
    int64_t n = 0, digits = 0;
    bool ok = true, dot = false, power = false;
    double x = 0;
    for (int64_t i = 0; i < t.len; i++) {
        uint8_t c = t.data[i], before = i ? t.data[i - 1] : 0, after = i + 1 < t.len ? t.data[i + 1] : 0;
        if (c >= '0' && c <= '9') digits++;
        else if (c == '_') { ok &= before >= '0' && before <= '9' && after >= '0' && after <= '9'; continue; }
        else if (c == '.') ok &= !dot && !power, dot = true;
        else if ((c | 32) == 'e') ok &= !power && digits > 0, power = true, digits = 0;
        else ok &= (c == '+' || c == '-') && (i == 0 || (before | 32) == 'e');
        text[n++] = (char)c;
    }
    text[n] = 0;
    if (ok && digits) x = strtod(text, NULL);
    else {      // the only words that are numbers
        const char *word = n && (text[0] == '+' || text[0] == '-') ? text + 1 : text;
        if (n != t.len || (strcasecmp(word, "inf") && strcasecmp(word, "infinity") && strcasecmp(word, "nan"))) rt_invalid(e, s, "f64");
        else x = (word[0] | 32) == 'n' ? NAN : text[0] == '-' ? -INFINITY : INFINITY;
    }
    if (text != small) free(text);
    return x;
}
static str rt_chr(int64_t c, rt_error *e) {
    rt_text t = {0};
    if (c >= 0 && c <= 0x10FFFF && !(c >= 0xD800 && c < 0xE000)) rt_put_char(&t, (uint32_t)c);
    else {
        int64_t$show(&t, c), rt_put_c(&t, " is not a character");
        rt_fail(e, RT_VALUE_ERROR, &t);
        return (str){0};
    }
    return rt_finish(&t);
}
static bool rt_check_utf8(const uint8_t *data, int64_t len, rt_error *e) {
    rt_text t = {0};
    if (rt_is_utf8(data, len)) return true;
    rt_put_c(&t, "these bytes are not valid UTF-8 text");
    rt_fail(e, RT_VALUE_ERROR, &t);
    return false;
}
static str rt_decode(str s, rt_error *e) { return rt_check_utf8(s.data, s.len, e) ? rt_share(s) : (str){0}; }
static str rt_decode_list(const uint8_t *data, int64_t len, rt_error *e) {
    return rt_check_utf8(data, len, e) ? rt_compact((str){data, len, NULL}) : (str){0};
}
static void rt_io_error(rt_error *e, str where, const char *problem) {
    rt_text t = {0};
    if (where.len) rt_put(&t, where), rt_put_c(&t, ": ");
    rt_put_c(&t, problem);
    rt_fail(e, RT_IO_ERROR, &t);
}
static str rt_read_file(str path, bool text, rt_error *e) {
    rt_text t = {0}, name = {0};
    const char *problem = NULL;
    size_t got = 1;
    rt_put(&name, path), *rt_room(&name, 1) = 0;
    errno = 0;
    FILE *file = rt_has_byte(path, 0) ? NULL : fopen((char *)RT_BYTES(name.block), "rb");
    while (file && got) {
        got = fread(rt_room(&t, 1 << 16), 1, 1 << 16, file);
        t.len -= (1 << 16) - (int64_t)got;
    }
    if (!file || ferror(file)) problem = errno ? strerror(errno) : "not a file name";
    else if (text && !rt_is_utf8(RT_BYTES(t.block), t.len)) problem = "not UTF-8 text";
    if (file) fclose(file);
    free(name.block);
    if (!problem) return rt_finish(&t);
    free(t.block);
    rt_io_error(e, path, problem);
    return (str){0};
}

// Writes a new file and then puts it in place, so that nobody ever reads half of it. Only this user can read it.
static void rt_write_file(str path, str text, rt_error *e) {
    rt_text name = {0};
    const char *problem = NULL;
    rt_put(&name, path), rt_put_c(&name, ".XXXXXX"), *rt_room(&name, 1) = 0;
    char *temporary = (char *)RT_BYTES(name.block);
    errno = 0;
    int to = rt_has_byte(path, 0) ? -1 : mkstemp(temporary);
    FILE *file = to < 0 ? NULL : fdopen(to, "wb");
    if (file) {
        fwrite(text.data, 1, (size_t)text.len, file);
        bool failed = ferror(file);
        failed |= fclose(file) != 0;
        char *final = strndup(temporary, (size_t)path.len);
        if (failed || rename(temporary, final)) problem = strerror(errno), unlink(temporary);
        free(final);
    } else problem = errno ? strerror(errno) : "not a file name";
    free(name.block);
    if (problem) rt_io_error(e, path, problem);
}

static double rt_time(void) {
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

#ifdef __APPLE__
typedef struct { str path; int64_t size, time; } rt_found;
typedef struct { rt_found *data; int64_t len, cap; } rt_finds;
typedef struct { pthread_mutex_t m; pthread_cond_t changed; char **folders; int64_t waiting, cap; int busy; rt_finds all; } rt_scanner;
static void rt_find_one(rt_finds *l, const char *folder, const char *name, int64_t size, int64_t time) {
    rt_text t = {0};
    size_t a = strlen(folder), b = name ? strlen(name) : 0;
    uint8_t *at = rt_room(&t, (int64_t)(a + b) + (name != NULL));
    memcpy(at, folder, a);
    if (name) at[a] = '/', memcpy(at + a + 1, name, b);
    if (l->len == l->cap) l->cap = l->cap * 2 + 64, l->data = rt_resize(l->data, l->cap, sizeof *l->data);
    l->data[l->len++] = (rt_found){rt_finish(&t), size, time};
}
static void *rt_scan_some(void *all) {      // several threads take folders from one pile, and put back those inside
    rt_scanner *s = all;
    rt_finds own = {0};
    enum { ROOM = 1 << 18 };
    char *room = rt_resize(NULL, ROOM, 1);
    struct attrlist want = {.bitmapcount = ATTR_BIT_MAP_COUNT, .fileattr = ATTR_FILE_ALLOCSIZE,
                            .commonattr = ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_NAME | ATTR_CMN_ERROR | ATTR_CMN_OBJTYPE | ATTR_CMN_MODTIME};
    setiopolicy_np(IOPOL_TYPE_VFS_MATERIALIZE_DATALESS_FILES, IOPOL_SCOPE_THREAD, IOPOL_MATERIALIZE_DATALESS_FILES_OFF);      // looking must not download
    pthread_mutex_lock(&s->m);
    for (;;) {
        while (!s->waiting && s->busy) pthread_cond_wait(&s->changed, &s->m);
        if (!s->waiting) break;
        char *folder = s->folders[--s->waiting];
        s->busy++;
        pthread_mutex_unlock(&s->m);
        int from = open(folder, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC), got = -1;
        while (from >= 0 && (got = getattrlistbulk(from, &want, room, ROOM, 0)) > 0)
            for (char *entry = room; got--; entry += *(uint32_t *)entry) {
                char *at = entry + sizeof(uint32_t);
                attribute_set_t has;
                memcpy(&has, at, sizeof has), at += sizeof has;
                bool failed = has.commonattr & ATTR_CMN_ERROR;
                if (failed) at += sizeof(uint32_t);
                attrreference_t where;
                memcpy(&where, at, sizeof where);
                const char *name = at + where.attr_dataoffset;
                at += sizeof where;
                fsobj_type_t type = VNON;
                struct timespec time = {0};
                off_t size = 0;
                if (has.commonattr & ATTR_CMN_OBJTYPE) memcpy(&type, at, sizeof type), at += sizeof type;
                if (has.commonattr & ATTR_CMN_MODTIME) memcpy(&time, at, sizeof time), at += sizeof time;
                if (has.fileattr & ATTR_FILE_ALLOCSIZE) memcpy(&size, at, sizeof size);
                if (failed) rt_find_one(&own, folder, name, -1, 0);
                else if (type == VREG) rt_find_one(&own, folder, name, size, time.tv_sec);
                else if (type == VDIR) {
                    char *inside;
                    if (asprintf(&inside, "%s/%s", folder, name) < 0) rt_stop(NO_LINE, "out of memory");
                    pthread_mutex_lock(&s->m);
                    if (s->waiting == s->cap) s->cap = s->cap * 2 + 64, s->folders = rt_resize(s->folders, s->cap, sizeof *s->folders);
                    s->folders[s->waiting++] = inside;
                    pthread_cond_signal(&s->changed);
                    pthread_mutex_unlock(&s->m);
                }
            }
        if (got < 0) rt_find_one(&own, folder, NULL, -1, 0);
        if (from >= 0) close(from);
        free(folder);
        pthread_mutex_lock(&s->m);
        if (!--s->busy && !s->waiting) pthread_cond_broadcast(&s->changed);
    }
    if (own.len) {
        s->all.data = rt_resize(s->all.data, s->all.len + own.len, sizeof *own.data);
        memcpy(s->all.data + s->all.len, own.data, (size_t)own.len * sizeof *own.data), s->all.len += own.len;
    }
    pthread_mutex_unlock(&s->m);
    free(own.data), free(room);
    return NULL;
}
// All files in a folder and the folders inside it, in no particular order: their real path, room on the disk and time of the last change.
// A folder that cannot be read is in there too, with the size -1. Links are not followed.
// shortcut: also enters other disks that are mounted in there, compare device numbers when that matters
static rt_finds rt_scan(str path, rt_error *e) {
    rt_scanner s = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, .waiting = 1, .cap = 1};
    char *given = strndup((const char *)path.data, (size_t)path.len), *root = realpath(given, NULL);      // without links and `..`
    int from = root ? open(root, O_RDONLY | O_DIRECTORY) : -1;
    free(given);
    if (from < 0) return rt_io_error(e, path, strerror(errno)), free(root), (rt_finds){0};
    close(from);
    s.folders = rt_resize(NULL, 1, sizeof *s.folders), s.folders[0] = root;
    pthread_t threads[8];
    int started = 0;
    while (started < 8 && !pthread_create(&threads[started], NULL, rt_scan_some, &s)) started++;
    if (!started) rt_scan_some(&s);
    while (started) pthread_join(threads[--started], NULL);
    free(s.folders);
    return s.all;
}

// The SHA-256 of a file as 64 hexadecimal digits. A file that is only in the cloud is an error, because looking must not download.
static str rt_sha256(str path, rt_error *e) {
    setiopolicy_np(IOPOL_TYPE_VFS_MATERIALIZE_DATALESS_FILES, IOPOL_SCOPE_THREAD, IOPOL_MATERIALIZE_DATALESS_FILES_OFF);
    char *name = strndup((const char *)path.data, (size_t)path.len);
    int from = rt_has_byte(path, 0) ? (errno = EINVAL, -1) : open(name, O_RDONLY | O_CLOEXEC | O_NONBLOCK);      // must not wait for a pipe
    free(name);
    CC_SHA256_CTX state;
    CC_SHA256_Init(&state);
    enum { ROOM = 1 << 18 };
    uint8_t *room = rt_resize(NULL, ROOM, 1), sum[CC_SHA256_DIGEST_LENGTH];
    ssize_t got = -1;
    while (from >= 0 && (got = read(from, room, ROOM)) > 0) CC_SHA256_Update(&state, room, (CC_LONG)got);
    int problem = errno;
    free(room);
    if (from >= 0) close(from);
    setiopolicy_np(IOPOL_TYPE_VFS_MATERIALIZE_DATALESS_FILES, IOPOL_SCOPE_THREAD, IOPOL_DEFAULT);
    if (got < 0) return rt_io_error(e, path, strerror(problem)), (str){0};
    CC_SHA256_Final(sum, &state);
    rt_text t = {0};
    uint8_t *at = rt_room(&t, 2 * sizeof sum);
    for (size_t i = 0; i < sizeof sum; i++) at[2 * i] = "0123456789abcdef"[sum[i] >> 4], at[2 * i + 1] = "0123456789abcdef"[sum[i] & 15];
    return rt_finish(&t);
}
#endif

// --- lists and dictionaries ---

// The index check is two signed tests on purpose. With the usual single unsigned test, clang does not learn
// that i >= 0, keeps checks that Rust drops, and bench/nbody runs 12% slower.
#define LIST(L, T, CLONE)                                                         \
    static inline T *L##$at(L *l, int64_t i, int line) {                          \
        if (UNLIKELY(i < 0 || i >= l->len)) rt_range(line, i, l->len);            \
        return &l->data[i];                                                       \
    }                                                                             \
    static inline T *L##$end(L *l, int64_t back, int line) {                      \
        return L##$at(l, l->len - back, line);                                    \
    }                                                                             \
    static L L##$new(int64_t n) {                                                 \
        n = n > 0 ? n : 0;                                                        \
        return (L){rt_resize(NULL, n, sizeof(T)), n, n};                          \
    }                                                                             \
    static L L##$from(const T *items, int64_t n) {                                \
        L l = L##$new(n);                                                         \
        memcpy(l.data, items, (size_t)n * sizeof(T));                             \
        return l;                                                                 \
    }                                                                             \
    static L L##$fill(T item, int64_t n) {                                        \
        L l = L##$new(n);                                                         \
        for (int64_t i = 0; i < l.len; i++) l.data[i] = item;                     \
        return l;                                                                 \
    }                                                                             \
    __attribute__((noinline)) static void L##$grow(L *l) {                        \
        l->cap = l->cap ? l->cap * 2 : 4;                                         \
        l->data = rt_resize(l->data, l->cap, sizeof(T));                          \
    }                                                                             \
    static inline void L##$append(L *l, T item) {                                 \
        if (UNLIKELY(l->len == l->cap)) L##$grow(l);                              \
        l->data[l->len++] = item;                                                 \
    }                                                                             \
    static inline T L##$pop(L *l, int line) {                                     \
        if (UNLIKELY(l->len == 0)) rt_stop(line, "pop from an empty list");       \
        return l->data[--l->len];                                                 \
    }                                                                             \
    static L L##$slice(const L *l, int64_t low, int64_t high) { /* borrowed */    \
        low = rt_clamp(low, l->len), high = rt_clamp(high, l->len);               \
        return low < high ? (L){l->data + low, high - low, 0} : (L){0};           \
    }                                                                             \
    static void L##$extend(L *l, const T *items, int64_t n) {                     \
        bool self = items == l->data;                                             \
        if (l->cap - l->len < n) {                                                \
            l->cap = (l->len + n) * 2;                                            \
            l->data = rt_resize(l->data, l->cap, sizeof(T));                      \
        }                                                                         \
        if (self) items = l->data;                                                \
        for (int64_t i = 0; i < n; i++) l->data[l->len + i] = CLONE(&items[i]);   \
        l->len += n;                                                              \
    }                                                                             \
    static void L##$reverse(L *l) {                                               \
        for (int64_t i = 0, j = l->len - 1; i < j; i++, j--) {                    \
            T item = l->data[i];                                                  \
            l->data[i] = l->data[j], l->data[j] = item;                           \
        }                                                                         \
    }                                                                             \
    static void L##$arrange(L *l, int64_t *order) {                               \
        L r = L##$new(l->len);                                                    \
        for (int64_t i = 0; i < r.len; i++) r.data[i] = l->data[order[i]];        \
        free(order), free(l->data);                                               \
        *l = r;                                                                   \
    }

// The positions of the keys in sorted order. Equal keys keep their order.
#define SORT(K, CMP)                                                                                  \
    static int64_t *K##$order(const K *keys, int64_t n) {                                             \
        int64_t *from = rt_resize(NULL, n, sizeof *from), *to = rt_resize(NULL, n, sizeof *to), *old; \
        for (int64_t i = 0; i < n; i++) from[i] = i;                                                  \
        for (int64_t width = 1; width < n; width *= 2) {                                              \
            for (int64_t low = 0; low < n; low += 2 * width) {                                        \
                int64_t mid = low + width < n ? low + width : n, i = low, j = mid;                    \
                int64_t high = low + 2 * width < n ? low + 2 * width : n;                             \
                for (int64_t k = low; k < high; k++) {                                                \
                    bool left = i < mid && (j >= high || CMP(keys[from[j]], keys[from[i]]) != -1);    \
                    to[k] = left ? from[i++] : from[j++];                                             \
                }                                                                                     \
            }                                                                                         \
            old = from, from = to, to = old;                                                          \
        }                                                                                             \
        free(to);                                                                                     \
        return from;                                                                                  \
    }

// Entries stay in the order they were added, as in Python. `index` is a hash table of positions in `entries`,
// counted from 1. It is at most half full. A removed entry keeps its place, with hash 0, until the next rebuild.
#define RT_USED ((uint64_t)1 << 63)
#define DICT_TYPE(D) typedef struct { struct D##$entry *entries; uint32_t *index; int64_t len, used, size; } D
#define DICT(D, K, V, HASH, EQ, CLONE, DROP, SHOW)                                                    \
    struct D##$entry { K key; V value; uint64_t hash; };                                              \
    static inline int64_t D##$next(const D *d, int64_t i) {                                           \
        while (i < d->used && !d->entries[i].hash) i++;                                               \
        return i;                                                                                     \
    }                                                                                                 \
    static inline struct D##$entry *D##$seek(const D *d, K key, uint64_t hash) {                      \
        if (UNLIKELY(!d->size)) return NULL;                                                          \
        for (uint64_t i = hash;; i++) {                                                               \
            uint32_t at = d->index[i & (uint64_t)(d->size - 1)];                                      \
            if (!at) return NULL;                                                                     \
            struct D##$entry *e = &d->entries[at - 1];                                                \
            if (e->hash == hash && EQ(e->key, key)) return e;                                         \
        }                                                                                             \
    }                                                                                                 \
    static inline V *D##$find(const D *d, K key) {                                                    \
        struct D##$entry *e = D##$seek(d, key, HASH(key) | RT_USED);                                  \
        return e ? &e->value : NULL;                                                                  \
    }                                                                                                 \
    STOP D##$missing(K key, int line) {                                                               \
        rt_text t = {0};                                                                              \
        SHOW(&t, key), *rt_room(&t, 1) = 0;                                                           \
        rt_stop(line, "key %s is not in the dictionary", (char *)RT_BYTES(t.block));                  \
    }                                                                                                 \
    static inline V *D##$at(const D *d, K key, int line) {                                            \
        V *v = D##$find(d, key);                                                                      \
        if (UNLIKELY(!v)) D##$missing(key, line);                                                     \
        return v;                                                                                     \
    }                                                                                                 \
    static inline void D##$link(D *d, uint64_t hash) {                                                \
        while (d->index[hash & (uint64_t)(d->size - 1)]) hash++;                                      \
        d->index[hash & (uint64_t)(d->size - 1)] = (uint32_t)++d->used;                               \
    }                                                                                                 \
    __attribute__((noinline)) static void D##$rebuild(D *d) {                                         \
        D n = {.len = d->len, .size = 8};                                                             \
        while (n.size / 4 < d->len) n.size *= 2;                                                      \
        if (n.size > UINT32_MAX) rt_stop(NO_LINE, "a dictionary cannot hold this many keys");         \
        n.index = rt_resize(NULL, n.size, sizeof *n.index);                                           \
        memset(n.index, 0, (size_t)n.size * sizeof *n.index);                                         \
        n.entries = rt_resize(NULL, n.size / 2, sizeof *n.entries);                                   \
        for (int64_t i = D##$next(d, 0); i < d->used; i = D##$next(d, i + 1)) {                       \
            n.entries[n.used] = d->entries[i];                                                        \
            D##$link(&n, d->entries[i].hash);                                                         \
        }                                                                                             \
        free(d->entries), free(d->index);                                                             \
        *d = n;                                                                                       \
    }                                                                                                 \
    static V *D##$put(D *d, K key) { /* the place for this key, zeroed if the key is new */           \
        uint64_t hash = HASH(key) | RT_USED;                                                          \
        struct D##$entry *e = D##$seek(d, key, hash);                                                 \
        if (e) return &e->value;                                                                      \
        key = CLONE(&key);                                                                            \
        if (d->used * 2 == d->size) D##$rebuild(d);                                                   \
        e = &d->entries[d->used];                                                                     \
        *e = (struct D##$entry){.key = key, .hash = hash};                                            \
        D##$link(d, hash), d->len++;                                                                  \
        return &e->value;                                                                             \
    }                                                                                                 \
    static bool D##$remove(D *d, K key, V *value) {                                                   \
        struct D##$entry *e = D##$seek(d, key, HASH(key) | RT_USED);                                  \
        if (!e) return false;                                                                         \
        *value = e->value;                                                                            \
        DROP(&e->key);                                                                                \
        e->hash = 0, d->len--;                                                                        \
        return true;                                                                                  \
    }

typedef struct { str *data; int64_t len, cap; } list$str;
LIST(list$str, str, str$clone)
// A text that is being cut into pieces, one at a time. The pieces are borrowed.
typedef struct { str s, by; const uint8_t *p, *end; int64_t left; } rt_cut;
static rt_cut rt_start(str s, str by, int64_t most, int line) {
    if (by.len == 0) rt_stop(line, "split() needs a separator that is not empty");
    return (rt_cut){s, by, s.data, s.data + s.len, most};
}
static inline bool rt_next_part(rt_cut *cut, str *part) {
    const uint8_t *p = cut->p, *end = cut->end, *next = p;
    if (cut->by.len > 0) {
        if (cut->left == INT64_MIN) return false;
        const uint8_t *found = cut->left ? rt_find((str){p, end - p, NULL}, cut->by) : NULL;
        *part = rt_part(cut->s, p - cut->s.data, (found ? found : end) - p);
        if (found) cut->p = found + cut->by.len, cut->left -= cut->left > 0;
        else cut->left = INT64_MIN;
        return true;
    }
    while (p < end && rt_in_set(rt_next_char(&next), cut->by)) p = next;
    if (p == end) return false;
    const uint8_t *from = p;
    if (*from < 0x80) next = rt_skip(from, end, 0x21);
    for (p = next; p < end; p = next) if (next = p, rt_in_set(rt_next_char(&next), cut->by)) break;
    *part = rt_part(cut->s, from - cut->s.data, p - from);
    cut->p = p;
    return true;
}
static inline bool rt_next_line(rt_cut *cut, str *part) {
    const uint8_t *p = cut->p, *end = cut->end, *from = p, *at = p;
    if (p == end) return false;
    for (p = at = rt_skip(p, end, 0x20); p < end; at = p) {
        uint32_t c = rt_next_char(&p);
        if (c > 0x1E && c < 0x85) continue;
        if (!((c >= 10 && c <= 13) || (c >= 0x1C && c <= 0x1E) || c == 0x85 || c == 0x2028 || c == 0x2029)) continue;
        if (c == '\r' && p < end && *p == '\n') p++;
        break;
    }
    *part = rt_part(cut->s, from - cut->s.data, at - from);
    cut->p = p;
    return true;
}
static inline bool rt_next_character(rt_cut *cut, str *part) {
    const uint8_t *from = cut->p;
    if (from == cut->end) return false;
    rt_next_char(&cut->p);
    *part = rt_part(cut->s, from - cut->s.data, cut->p - from);
    return true;
}
static list$str rt_split(str s, str by, int64_t most, int line) {
    list$str l = {0};
    rt_cut cut = rt_start(s, by, most, line);
    for (str part; rt_next_part(&cut, &part);) list$str$append(&l, rt_share(part));
    return l;
}
static list$str rt_splitlines(str s) {
    list$str l = {0};
    rt_cut cut = rt_start(s, RT_SPACE, -1, 0);
    for (str part; rt_next_line(&cut, &part);) list$str$append(&l, rt_share(part));
    return l;
}
static str rt_join(str by, list$str parts) {
    rt_text t = {0};
    for (int64_t i = 0; i < parts.len; i++) {
        if (i) rt_put(&t, by);
        rt_put(&t, parts.data[i]);
    }
    return rt_finish(&t);
}
static list$str rt_arguments(int count, char **words) {
    list$str l = {0};
    for (int i = 0; i < count; i++) {
        str s = {(const uint8_t *)words[i], (int64_t)strlen(words[i]), NULL};
        if (!rt_is_utf8(s.data, s.len)) rt_exit((str){(const uint8_t *)"an argument is not UTF-8 text", 29, NULL});
        list$str$append(&l, rt_compact(s));
    }
    return l;
}

// --- tasks and locks ---

static void rt_uncaught(const char *where, rt_error e);      // written by the compiler, ends the program
// shortcut: one system thread for each running task, use an event loop if tens of thousands must run at once
typedef struct {
    pthread_mutex_t m;
    pthread_cond_t changed;
    pthread_attr_t kind;
    int64_t running, limit;      // limit 0: not open
} rt_group;
typedef struct rt_job {      // its arguments and result follow it
    rt_group *group;
    void (*run)(struct rt_job *), (*end)(struct rt_job *);
    rt_error err;            // kind -1: handed out by result()
    int64_t refs;            // the thread and the handle
    bool done;
} rt_job;
static void rt_open(rt_group *g, int64_t limit, int line) {
    if (limit < 1) rt_stop(line, "the limit of tasks() must be at least 1");
    *g = (rt_group){.limit = limit};
    pthread_mutex_init(&g->m, NULL), pthread_cond_init(&g->changed, NULL), pthread_attr_init(&g->kind);
    pthread_attr_setdetachstate(&g->kind, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&g->kind, 8 << 20);      // as much as main() has
}
static void rt_wait(rt_group *g) {
    if (!g->limit) return;
    pthread_mutex_lock(&g->m);
    while (g->running) pthread_cond_wait(&g->changed, &g->m);
    pthread_mutex_unlock(&g->m);
    pthread_mutex_destroy(&g->m), pthread_cond_destroy(&g->changed), pthread_attr_destroy(&g->kind);
    g->limit = 0;
}
static void rt_unref(rt_job *job) {
    if (__atomic_sub_fetch(&job->refs, 1, __ATOMIC_ACQ_REL)) return;
    if (job->err.kind > 0) rt_uncaught("a task", job->err);      // nobody asked for the result
    job->end(job);
    free(job);
}
static void *rt_run(void *p) {
    rt_job *job = p;
    rt_group *g = job->group;
    job->run(job);
    free(rt_out.block);
    pthread_mutex_lock(&g->m);
    __atomic_store_n(&job->done, true, __ATOMIC_RELEASE);
    rt_unref(job);      // before the group can end, so that nothing of a task outlives it
    g->running--;
    pthread_cond_broadcast(&g->changed);
    pthread_mutex_unlock(&g->m);
    return NULL;
}
static void rt_begin(rt_group *g, rt_job *job, int line) {
    pthread_t thread;
    job->group = g, job->refs = 2;
    pthread_mutex_lock(&g->m);
    while (g->running >= g->limit) pthread_cond_wait(&g->changed, &g->m);
    int64_t running = ++g->running;
    for (int problem; (problem = pthread_create(&thread, &g->kind, rt_run, job)); running = g->running) {
        // No room for another thread: try again when one of ours has ended.
        if (running == 1) rt_stop(line, "cannot start a task: %s", strerror(problem));
        while (g->running == running) pthread_cond_wait(&g->changed, &g->m);
    }
    pthread_mutex_unlock(&g->m);
}
// shortcut: a failed task hands out its error only once, copy the error if that is ever in the way
static void rt_result(rt_job *job, int line, rt_error *e) {
    if (!__atomic_load_n(&job->done, __ATOMIC_ACQUIRE)) {      // so its group is still open
        rt_group *g = job->group;
        pthread_mutex_lock(&g->m);
        while (!job->done) pthread_cond_wait(&g->changed, &g->m);
        pthread_mutex_unlock(&g->m);
    }
    if (job->err.kind < 0) rt_stop(line, "this task failed, and its error was already taken");
    if (job->err.kind) *e = job->err, job->err.kind = -1;
}
static void rt_lock(pthread_mutex_t *m, int line) {
    if (pthread_mutex_lock(m)) rt_stop(line, "this task already holds this lock");
}
static void rt_unlock(pthread_mutex_t **m) { if (*m) pthread_mutex_unlock(*m), *m = NULL; }
#define LOCK(L, T)                                                                \
    struct L##$box { pthread_mutex_t m; T value; };                               \
    static L L##$new(T value) {                                                   \
        L l = {rt_resize(NULL, 1, sizeof *l.box)};                                \
        pthread_mutexattr_t kind;                                                 \
        pthread_mutexattr_init(&kind);                                            \
        pthread_mutexattr_settype(&kind, PTHREAD_MUTEX_ERRORCHECK);               \
        pthread_mutex_init(&l.box->m, &kind), pthread_mutexattr_destroy(&kind);   \
        l.box->value = value;                                                     \
        return l;                                                                 \
    }

// --- network ---

// fd is one more than the number the system gave, so that 0 means none.
typedef struct { int fd; } net$Listener;
typedef struct { int fd; uint8_t *data; int64_t from, len, cap; } net$Conn;      // read, but not used yet: data[from..len]
#define SINGLE(T)                                                                 \
    static T T##$take(T *p) { T v = *p; *p = (T){0}; return v; }                  \
    static T *T##$set(T *p, T v) { T##$drop(p); *p = v; return p; }               \
    static T T##$clone(const T *p) { __builtin_trap(); } /* the compiler refuses to copy these */
static void net$Listener$drop(net$Listener *l) { if (l->fd) close(l->fd - 1); l->fd = 0; }
static void net$Conn$drop(net$Conn *c) { if (c->fd) close(c->fd - 1); free(c->data); *c = (net$Conn){0}; }
SINGLE(net$Listener)
SINGLE(net$Conn)
static net$Listener rt_listen(str address, rt_error *e) {      // "host:port", without a host for every network
    char text[300] = "", *host = text, *port;
    struct addrinfo want = {.ai_flags = AI_PASSIVE, .ai_socktype = SOCK_STREAM}, *all = NULL;
    const char *problem = "not an address such as 127.0.0.1:7070";
    if (address.len < (int64_t)sizeof text && !rt_has_byte(address, 0)) memcpy(text, address.data, (size_t)address.len);
    if ((port = strrchr(text, ':'))) {
        *port++ = 0;
        if (*host == '[' && port[-2] == ']') host++, port[-2] = 0;
        int failed = getaddrinfo(*host ? host : NULL, port, &want, &all);
        if (failed) problem = gai_strerror(failed);
    }
    for (struct addrinfo *a = all; a; a = a->ai_next) {
        int fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol), yes = 1;
        if (fd >= 0) setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
        if (fd >= 0 && !bind(fd, a->ai_addr, a->ai_addrlen) && !listen(fd, SOMAXCONN)) {
            signal(SIGPIPE, SIG_IGN);      // writing to a client that has left is an error, not the end of the server
            struct rlimit files;      // often only 256 to begin with
            getrlimit(RLIMIT_NOFILE, &files);
            files.rlim_cur = files.rlim_max < 10240 ? files.rlim_max : 10240;
            setrlimit(RLIMIT_NOFILE, &files);
            freeaddrinfo(all);
            return (net$Listener){fd + 1};
        }
        problem = strerror(errno);
        if (fd >= 0) close(fd);
    }
    if (all) freeaddrinfo(all);
    rt_io_error(e, address, problem);
    return (net$Listener){0};
}
static net$Conn rt_accept(net$Listener *l) {
    for (int yes = 1;;) {
        int fd = accept(l->fd - 1, NULL, NULL);
        if (fd < 0) {      // a client that left again, or too many open files, which passes when another one leaves
            if (errno != EINTR && errno != ECONNABORTED) usleep(10000);
            continue;
        }
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes);
        return (net$Conn){fd + 1, rt_resize(NULL, 8192, 1), 0, 0, 8192};
    }
}
// The next line without its line break. False at the end, or if it raises.
static bool rt_read_line(net$Conn *c, int64_t limit, str *line, rt_error *e) {
    const char *problem = NULL;
    bool closed = false;
    for (int64_t seen = 0; !problem;) {
        const uint8_t *from = c->data + c->from, *end = NULL;
        int64_t len = c->len - c->from;
        if (len > seen) end = memchr(from + seen, '\n', (size_t)(len - seen));
        if (end || closed) {
            if (!len) return false;
            if (end) len = end - from;
            c->from += len + (end != NULL);
            if (end && len && from[len - 1] == '\r') len--;
            if (len > limit) problem = "a line is longer than the limit";
            else if (!rt_is_utf8(from, len)) problem = "not UTF-8 text";
            else return *line = rt_compact((str){from, len, NULL}), true;
        } else if (len - 1 > limit) {
            problem = "a line is longer than the limit";
        } else {
            memmove(c->data, from, (size_t)len);
            c->from = 0, c->len = seen = len;
            if (c->cap == len) c->data = rt_resize(c->data, c->cap *= 2, 1);
            int64_t got = recv(c->fd - 1, c->data + len, (size_t)(c->cap - len), 0);
            if (got >= 0) c->len += got, closed = !got;
            else if (errno != EINTR) problem = strerror(errno);
        }
    }
    rt_io_error(e, (str){0}, problem);
    return false;
}
static void rt_write(net$Conn *c, str s, rt_error *e) {
    for (int64_t sent = 0; sent < s.len;) {
        int64_t n = send(c->fd - 1, s.data + sent, (size_t)(s.len - sent), 0);
        if (n >= 0) sent += n;
        else if (errno != EINTR) return rt_io_error(e, (str){0}, strerror(errno));
    }
}

// --- modules for Python ---

// NAME$pack gives Python a value, or NULL if that raises. NAME$unpack reads one into zeroed memory. If it raises
// it gives false, and `out` holds what was finished, which the caller frees as usual.
#ifdef MODULE
static PyObject *int64_t$pack(int64_t n) { return PyLong_FromLongLong(n); }
static PyObject *uint64_t$pack(uint64_t n) { return PyLong_FromUnsignedLongLong(n); }
static PyObject *uint8_t$pack(uint8_t n) { return PyLong_FromLong(n); }
static PyObject *double$pack(double x) { return PyFloat_FromDouble(x); }
static PyObject *bool$pack(bool b) { return PyBool_FromLong(b); }
static PyObject *str$pack(str s) { return PyUnicode_DecodeUTF8(s.len ? (char *)s.data : "", s.len, NULL); }
static PyObject *bytes$pack(str s) { return PyBytes_FromStringAndSize((char *)s.data, s.len); }
// Numbers go back as one block, an array.array: making a Python object for each takes longer than most loops here.
static PyObject *rt_array_type, *rt_frombytes;
static PyObject *rt_block_of(const char *code, const void *data, int64_t size) {
    PyObject *text = PyUnicode_FromString(code), *array = text ? PyObject_CallOneArg(rt_array_type, text) : NULL;
    Py_XDECREF(text);
    if (!array || !size) return array;
    PyObject *view = PyMemoryView_FromMemory((char *)data, size, PyBUF_READ);
    PyObject *done = view ? PyObject_CallMethodOneArg(array, rt_frombytes, view) : NULL;
    if (!done) Py_CLEAR(array);
    Py_XDECREF(view), Py_XDECREF(done);
    return array;
}

static bool rt_wrong(PyObject *o, const char *wanted) {
    PyErr_Format(PyExc_TypeError, "expected %s, found %.100s", wanted, Py_TYPE(o)->tp_name);
    return false;
}
static bool int64_t$unpack(PyObject *o, int64_t *out) {
    *out = PyLong_AsLongLong(o);
    return *out != -1 || !PyErr_Occurred();
}
static bool uint64_t$unpack(PyObject *o, uint64_t *out) {
    PyObject *n = PyNumber_Index(o);
    if (!n) return false;
    *out = PyLong_AsUnsignedLongLong(n);
    Py_DECREF(n);
    return *out != UINT64_MAX || !PyErr_Occurred();
}
static bool uint8_t$unpack(PyObject *o, uint8_t *out) {
    int64_t n;
    if (!int64_t$unpack(o, &n)) return false;
    *out = (uint8_t)n;
    if (n != *out) PyErr_SetString(PyExc_OverflowError, "number does not fit in u8");
    return n == *out;
}
static bool double$unpack(PyObject *o, double *out) {
    *out = PyFloat_AsDouble(o);
    return *out != -1 || !PyErr_Occurred();
}
static bool bool$unpack(PyObject *o, bool *out) {
    *out = o == Py_True;
    return PyBool_Check(o) || rt_wrong(o, "True or False");
}
static bool str$unpack(PyObject *o, str *out) {
    Py_ssize_t len;
    if (!PyUnicode_Check(o)) return rt_wrong(o, "a str");
    const char *data = PyUnicode_AsUTF8AndSize(o, &len);
    if (data) *out = rt_compact((str){(const uint8_t *)data, len, NULL});
    return data;
}
static bool bytes$unpack(PyObject *o, str *out) {
    if (!PyBytes_Check(o)) return rt_wrong(o, "bytes");
    *out = rt_compact((str){(const uint8_t *)PyBytes_AS_STRING(o), PyBytes_GET_SIZE(o), NULL});
    return true;
}

// The numbers of an array: borrowed until `keep` is released, or copied if `keep` is NULL or they do not lie side by side.
typedef struct { void *data; int64_t len, cap; } rt_numbers;
static bool rt_array(PyObject *o, const char *codes, const char *type, int64_t size, Py_buffer *keep, rt_numbers *out) {
    Py_buffer own, *b = keep ? keep : &own;
    if (PyObject_GetBuffer(o, b, PyBUF_RECORDS_RO)) return false;
    const char *format = b->format ? b->format : "B", *code = format + (*format && strchr("@=<", *format) && format[1]);
    bool ok = false;
    if (b->ndim != 1) {
        PyErr_Format(PyExc_TypeError, "expected one row of numbers, found an array with %d dimensions", b->ndim);
    } else if (!*code || code[1] || !strchr(codes, *code) || b->itemsize != size) {
        PyErr_Format(PyExc_TypeError, "expected an array of numbers (%s), found one of format '%.50s' with %zd bytes per item", type, format, b->itemsize);
    } else {
        *out = (rt_numbers){b->buf, b->len / size, 0};
        if (keep && b->strides[0] == size && (uintptr_t)b->buf % (uintptr_t)size == 0) return true;
        out->data = rt_resize(NULL, out->len, (size_t)size), out->cap = out->len;
        ok = !out->len || !PyBuffer_ToContiguous(out->data, b, b->len, 'C');
    }
    PyBuffer_Release(b);
    return ok;
}
static void rt_blame(const char *name) {      // says which argument was wrong
    PyObject *e = PyErr_GetRaisedException(), *type = (PyObject *)Py_TYPE(e);
    if (type != PyExc_TypeError && type != PyExc_OverflowError) return PyErr_SetRaisedException(e);
    PyErr_Format(type, "%s: %S", name, e);
    Py_DECREF(e);
}
#endif

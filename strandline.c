static const char *const rt_files[] = {"src/main.tiny", "src/copies.tiny", "src/disk.tiny", "src/seats.tiny"};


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

static const uint32_t rt_lower_map[][3] = {{192, 224, 0}, {193, 225, 0}, {194, 226, 0}, {195, 227, 0}, {196, 228, 0}, {197, 229, 0}, {198, 230, 0}, {199, 231, 0}, {200, 232, 0}, {201, 233, 0}, {202, 234, 0}, {203, 235, 0}, {204, 236, 0}, {205, 237, 0}, {206, 238, 0}, {207, 239, 0}, {208, 240, 0}, {209, 241, 0}, {210, 242, 0}, {211, 243, 0}, {212, 244, 0}, {213, 245, 0}, {214, 246, 0}, {216, 248, 0}, {217, 249, 0}, {218, 250, 0}, {219, 251, 0}, {220, 252, 0}, {221, 253, 0}, {222, 254, 0}, {256, 257, 0}, {258, 259, 0}, {260, 261, 0}, {262, 263, 0}, {264, 265, 0}, {266, 267, 0}, {268, 269, 0}, {270, 271, 0}, {272, 273, 0}, {274, 275, 0}, {276, 277, 0}, {278, 279, 0}, {280, 281, 0}, {282, 283, 0}, {284, 285, 0}, {286, 287, 0}, {288, 289, 0}, {290, 291, 0}, {292, 293, 0}, {294, 295, 0}, {296, 297, 0}, {298, 299, 0}, {300, 301, 0}, {302, 303, 0}, {304, 105, 775}, {306, 307, 0}, {308, 309, 0}, {310, 311, 0}, {313, 314, 0}, {315, 316, 0}, {317, 318, 0}, {319, 320, 0}, {321, 322, 0}, {323, 324, 0}, {325, 326, 0}, {327, 328, 0}, {330, 331, 0}, {332, 333, 0}, {334, 335, 0}, {336, 337, 0}, {338, 339, 0}, {340, 341, 0}, {342, 343, 0}, {344, 345, 0}, {346, 347, 0}, {348, 349, 0}, {350, 351, 0}, {352, 353, 0}, {354, 355, 0}, {356, 357, 0}, {358, 359, 0}, {360, 361, 0}, {362, 363, 0}, {364, 365, 0}, {366, 367, 0}, {368, 369, 0}, {370, 371, 0}, {372, 373, 0}, {374, 375, 0}, {376, 255, 0}, {377, 378, 0}, {379, 380, 0}, {381, 382, 0}, {385, 595, 0}, {386, 387, 0}, {388, 389, 0}, {390, 596, 0}, {391, 392, 0}, {393, 598, 0}, {394, 599, 0}, {395, 396, 0}, {398, 477, 0}, {399, 601, 0}, {400, 603, 0}, {401, 402, 0}, {403, 608, 0}, {404, 611, 0}, {406, 617, 0}, {407, 616, 0}, {408, 409, 0}, {412, 623, 0}, {413, 626, 0}, {415, 629, 0}, {416, 417, 0}, {418, 419, 0}, {420, 421, 0}, {422, 640, 0}, {423, 424, 0}, {425, 643, 0}, {428, 429, 0}, {430, 648, 0}, {431, 432, 0}, {433, 650, 0}, {434, 651, 0}, {435, 436, 0}, {437, 438, 0}, {439, 658, 0}, {440, 441, 0}, {444, 445, 0}, {452, 454, 0}, {453, 454, 0}, {455, 457, 0}, {456, 457, 0}, {458, 460, 0}, {459, 460, 0}, {461, 462, 0}, {463, 464, 0}, {465, 466, 0}, {467, 468, 0}, {469, 470, 0}, {471, 472, 0}, {473, 474, 0}, {475, 476, 0}, {478, 479, 0}, {480, 481, 0}, {482, 483, 0}, {484, 485, 0}, {486, 487, 0}, {488, 489, 0}, {490, 491, 0}, {492, 493, 0}, {494, 495, 0}, {497, 499, 0}, {498, 499, 0}, {500, 501, 0}, {502, 405, 0}, {503, 447, 0}, {504, 505, 0}, {506, 507, 0}, {508, 509, 0}, {510, 511, 0}, {512, 513, 0}, {514, 515, 0}, {516, 517, 0}, {518, 519, 0}, {520, 521, 0}, {522, 523, 0}, {524, 525, 0}, {526, 527, 0}, {528, 529, 0}, {530, 531, 0}, {532, 533, 0}, {534, 535, 0}, {536, 537, 0}, {538, 539, 0}, {540, 541, 0}, {542, 543, 0}, {544, 414, 0}, {546, 547, 0}, {548, 549, 0}, {550, 551, 0}, {552, 553, 0}, {554, 555, 0}, {556, 557, 0}, {558, 559, 0}, {560, 561, 0}, {562, 563, 0}, {570, 11365, 0}, {571, 572, 0}, {573, 410, 0}, {574, 11366, 0}, {577, 578, 0}, {579, 384, 0}, {580, 649, 0}, {581, 652, 0}, {582, 583, 0}, {584, 585, 0}, {586, 587, 0}, {588, 589, 0}, {590, 591, 0}, {880, 881, 0}, {882, 883, 0}, {886, 887, 0}, {895, 1011, 0}, {902, 940, 0}, {904, 941, 0}, {905, 942, 0}, {906, 943, 0}, {908, 972, 0}, {910, 973, 0}, {911, 974, 0}, {913, 945, 0}, {914, 946, 0}, {915, 947, 0}, {916, 948, 0}, {917, 949, 0}, {918, 950, 0}, {919, 951, 0}, {920, 952, 0}, {921, 953, 0}, {922, 954, 0}, {923, 955, 0}, {924, 956, 0}, {925, 957, 0}, {926, 958, 0}, {927, 959, 0}, {928, 960, 0}, {929, 961, 0}, {931, 963, 0}, {932, 964, 0}, {933, 965, 0}, {934, 966, 0}, {935, 967, 0}, {936, 968, 0}, {937, 969, 0}, {938, 970, 0}, {939, 971, 0}, {975, 983, 0}, {984, 985, 0}, {986, 987, 0}, {988, 989, 0}, {990, 991, 0}, {992, 993, 0}, {994, 995, 0}, {996, 997, 0}, {998, 999, 0}, {1000, 1001, 0}, {1002, 1003, 0}, {1004, 1005, 0}, {1006, 1007, 0}, {1012, 952, 0}, {1015, 1016, 0}, {1017, 1010, 0}, {1018, 1019, 0}, {1021, 891, 0}, {1022, 892, 0}, {1023, 893, 0}, {1024, 1104, 0}, {1025, 1105, 0}, {1026, 1106, 0}, {1027, 1107, 0}, {1028, 1108, 0}, {1029, 1109, 0}, {1030, 1110, 0}, {1031, 1111, 0}, {1032, 1112, 0}, {1033, 1113, 0}, {1034, 1114, 0}, {1035, 1115, 0}, {1036, 1116, 0}, {1037, 1117, 0}, {1038, 1118, 0}, {1039, 1119, 0}, {1040, 1072, 0}, {1041, 1073, 0}, {1042, 1074, 0}, {1043, 1075, 0}, {1044, 1076, 0}, {1045, 1077, 0}, {1046, 1078, 0}, {1047, 1079, 0}, {1048, 1080, 0}, {1049, 1081, 0}, {1050, 1082, 0}, {1051, 1083, 0}, {1052, 1084, 0}, {1053, 1085, 0}, {1054, 1086, 0}, {1055, 1087, 0}, {1056, 1088, 0}, {1057, 1089, 0}, {1058, 1090, 0}, {1059, 1091, 0}, {1060, 1092, 0}, {1061, 1093, 0}, {1062, 1094, 0}, {1063, 1095, 0}, {1064, 1096, 0}, {1065, 1097, 0}, {1066, 1098, 0}, {1067, 1099, 0}, {1068, 1100, 0}, {1069, 1101, 0}, {1070, 1102, 0}, {1071, 1103, 0}, {1120, 1121, 0}, {1122, 1123, 0}, {1124, 1125, 0}, {1126, 1127, 0}, {1128, 1129, 0}, {1130, 1131, 0}, {1132, 1133, 0}, {1134, 1135, 0}, {1136, 1137, 0}, {1138, 1139, 0}, {1140, 1141, 0}, {1142, 1143, 0}, {1144, 1145, 0}, {1146, 1147, 0}, {1148, 1149, 0}, {1150, 1151, 0}, {1152, 1153, 0}, {1162, 1163, 0}, {1164, 1165, 0}, {1166, 1167, 0}, {1168, 1169, 0}, {1170, 1171, 0}, {1172, 1173, 0}, {1174, 1175, 0}, {1176, 1177, 0}, {1178, 1179, 0}, {1180, 1181, 0}, {1182, 1183, 0}, {1184, 1185, 0}, {1186, 1187, 0}, {1188, 1189, 0}, {1190, 1191, 0}, {1192, 1193, 0}, {1194, 1195, 0}, {1196, 1197, 0}, {1198, 1199, 0}, {1200, 1201, 0}, {1202, 1203, 0}, {1204, 1205, 0}, {1206, 1207, 0}, {1208, 1209, 0}, {1210, 1211, 0}, {1212, 1213, 0}, {1214, 1215, 0}, {1216, 1231, 0}, {1217, 1218, 0}, {1219, 1220, 0}, {1221, 1222, 0}, {1223, 1224, 0}, {1225, 1226, 0}, {1227, 1228, 0}, {1229, 1230, 0}, {1232, 1233, 0}, {1234, 1235, 0}, {1236, 1237, 0}, {1238, 1239, 0}, {1240, 1241, 0}, {1242, 1243, 0}, {1244, 1245, 0}, {1246, 1247, 0}, {1248, 1249, 0}, {1250, 1251, 0}, {1252, 1253, 0}, {1254, 1255, 0}, {1256, 1257, 0}, {1258, 1259, 0}, {1260, 1261, 0}, {1262, 1263, 0}, {1264, 1265, 0}, {1266, 1267, 0}, {1268, 1269, 0}, {1270, 1271, 0}, {1272, 1273, 0}, {1274, 1275, 0}, {1276, 1277, 0}, {1278, 1279, 0}, {1280, 1281, 0}, {1282, 1283, 0}, {1284, 1285, 0}, {1286, 1287, 0}, {1288, 1289, 0}, {1290, 1291, 0}, {1292, 1293, 0}, {1294, 1295, 0}, {1296, 1297, 0}, {1298, 1299, 0}, {1300, 1301, 0}, {1302, 1303, 0}, {1304, 1305, 0}, {1306, 1307, 0}, {1308, 1309, 0}, {1310, 1311, 0}, {1312, 1313, 0}, {1314, 1315, 0}, {1316, 1317, 0}, {1318, 1319, 0}, {1320, 1321, 0}, {1322, 1323, 0}, {1324, 1325, 0}, {1326, 1327, 0}, {1329, 1377, 0}, {1330, 1378, 0}, {1331, 1379, 0}, {1332, 1380, 0}, {1333, 1381, 0}, {1334, 1382, 0}, {1335, 1383, 0}, {1336, 1384, 0}, {1337, 1385, 0}, {1338, 1386, 0}, {1339, 1387, 0}, {1340, 1388, 0}, {1341, 1389, 0}, {1342, 1390, 0}, {1343, 1391, 0}, {1344, 1392, 0}, {1345, 1393, 0}, {1346, 1394, 0}, {1347, 1395, 0}, {1348, 1396, 0}, {1349, 1397, 0}, {1350, 1398, 0}, {1351, 1399, 0}, {1352, 1400, 0}, {1353, 1401, 0}, {1354, 1402, 0}, {1355, 1403, 0}, {1356, 1404, 0}, {1357, 1405, 0}, {1358, 1406, 0}, {1359, 1407, 0}, {1360, 1408, 0}, {1361, 1409, 0}, {1362, 1410, 0}, {1363, 1411, 0}, {1364, 1412, 0}, {1365, 1413, 0}, {1366, 1414, 0}, {4256, 11520, 0}, {4257, 11521, 0}, {4258, 11522, 0}, {4259, 11523, 0}, {4260, 11524, 0}, {4261, 11525, 0}, {4262, 11526, 0}, {4263, 11527, 0}, {4264, 11528, 0}, {4265, 11529, 0}, {4266, 11530, 0}, {4267, 11531, 0}, {4268, 11532, 0}, {4269, 11533, 0}, {4270, 11534, 0}, {4271, 11535, 0}, {4272, 11536, 0}, {4273, 11537, 0}, {4274, 11538, 0}, {4275, 11539, 0}, {4276, 11540, 0}, {4277, 11541, 0}, {4278, 11542, 0}, {4279, 11543, 0}, {4280, 11544, 0}, {4281, 11545, 0}, {4282, 11546, 0}, {4283, 11547, 0}, {4284, 11548, 0}, {4285, 11549, 0}, {4286, 11550, 0}, {4287, 11551, 0}, {4288, 11552, 0}, {4289, 11553, 0}, {4290, 11554, 0}, {4291, 11555, 0}, {4292, 11556, 0}, {4293, 11557, 0}, {4295, 11559, 0}, {4301, 11565, 0}, {5024, 43888, 0}, {5025, 43889, 0}, {5026, 43890, 0}, {5027, 43891, 0}, {5028, 43892, 0}, {5029, 43893, 0}, {5030, 43894, 0}, {5031, 43895, 0}, {5032, 43896, 0}, {5033, 43897, 0}, {5034, 43898, 0}, {5035, 43899, 0}, {5036, 43900, 0}, {5037, 43901, 0}, {5038, 43902, 0}, {5039, 43903, 0}, {5040, 43904, 0}, {5041, 43905, 0}, {5042, 43906, 0}, {5043, 43907, 0}, {5044, 43908, 0}, {5045, 43909, 0}, {5046, 43910, 0}, {5047, 43911, 0}, {5048, 43912, 0}, {5049, 43913, 0}, {5050, 43914, 0}, {5051, 43915, 0}, {5052, 43916, 0}, {5053, 43917, 0}, {5054, 43918, 0}, {5055, 43919, 0}, {5056, 43920, 0}, {5057, 43921, 0}, {5058, 43922, 0}, {5059, 43923, 0}, {5060, 43924, 0}, {5061, 43925, 0}, {5062, 43926, 0}, {5063, 43927, 0}, {5064, 43928, 0}, {5065, 43929, 0}, {5066, 43930, 0}, {5067, 43931, 0}, {5068, 43932, 0}, {5069, 43933, 0}, {5070, 43934, 0}, {5071, 43935, 0}, {5072, 43936, 0}, {5073, 43937, 0}, {5074, 43938, 0}, {5075, 43939, 0}, {5076, 43940, 0}, {5077, 43941, 0}, {5078, 43942, 0}, {5079, 43943, 0}, {5080, 43944, 0}, {5081, 43945, 0}, {5082, 43946, 0}, {5083, 43947, 0}, {5084, 43948, 0}, {5085, 43949, 0}, {5086, 43950, 0}, {5087, 43951, 0}, {5088, 43952, 0}, {5089, 43953, 0}, {5090, 43954, 0}, {5091, 43955, 0}, {5092, 43956, 0}, {5093, 43957, 0}, {5094, 43958, 0}, {5095, 43959, 0}, {5096, 43960, 0}, {5097, 43961, 0}, {5098, 43962, 0}, {5099, 43963, 0}, {5100, 43964, 0}, {5101, 43965, 0}, {5102, 43966, 0}, {5103, 43967, 0}, {5104, 5112, 0}, {5105, 5113, 0}, {5106, 5114, 0}, {5107, 5115, 0}, {5108, 5116, 0}, {5109, 5117, 0}, {7305, 7306, 0}, {7312, 4304, 0}, {7313, 4305, 0}, {7314, 4306, 0}, {7315, 4307, 0}, {7316, 4308, 0}, {7317, 4309, 0}, {7318, 4310, 0}, {7319, 4311, 0}, {7320, 4312, 0}, {7321, 4313, 0}, {7322, 4314, 0}, {7323, 4315, 0}, {7324, 4316, 0}, {7325, 4317, 0}, {7326, 4318, 0}, {7327, 4319, 0}, {7328, 4320, 0}, {7329, 4321, 0}, {7330, 4322, 0}, {7331, 4323, 0}, {7332, 4324, 0}, {7333, 4325, 0}, {7334, 4326, 0}, {7335, 4327, 0}, {7336, 4328, 0}, {7337, 4329, 0}, {7338, 4330, 0}, {7339, 4331, 0}, {7340, 4332, 0}, {7341, 4333, 0}, {7342, 4334, 0}, {7343, 4335, 0}, {7344, 4336, 0}, {7345, 4337, 0}, {7346, 4338, 0}, {7347, 4339, 0}, {7348, 4340, 0}, {7349, 4341, 0}, {7350, 4342, 0}, {7351, 4343, 0}, {7352, 4344, 0}, {7353, 4345, 0}, {7354, 4346, 0}, {7357, 4349, 0}, {7358, 4350, 0}, {7359, 4351, 0}, {7680, 7681, 0}, {7682, 7683, 0}, {7684, 7685, 0}, {7686, 7687, 0}, {7688, 7689, 0}, {7690, 7691, 0}, {7692, 7693, 0}, {7694, 7695, 0}, {7696, 7697, 0}, {7698, 7699, 0}, {7700, 7701, 0}, {7702, 7703, 0}, {7704, 7705, 0}, {7706, 7707, 0}, {7708, 7709, 0}, {7710, 7711, 0}, {7712, 7713, 0}, {7714, 7715, 0}, {7716, 7717, 0}, {7718, 7719, 0}, {7720, 7721, 0}, {7722, 7723, 0}, {7724, 7725, 0}, {7726, 7727, 0}, {7728, 7729, 0}, {7730, 7731, 0}, {7732, 7733, 0}, {7734, 7735, 0}, {7736, 7737, 0}, {7738, 7739, 0}, {7740, 7741, 0}, {7742, 7743, 0}, {7744, 7745, 0}, {7746, 7747, 0}, {7748, 7749, 0}, {7750, 7751, 0}, {7752, 7753, 0}, {7754, 7755, 0}, {7756, 7757, 0}, {7758, 7759, 0}, {7760, 7761, 0}, {7762, 7763, 0}, {7764, 7765, 0}, {7766, 7767, 0}, {7768, 7769, 0}, {7770, 7771, 0}, {7772, 7773, 0}, {7774, 7775, 0}, {7776, 7777, 0}, {7778, 7779, 0}, {7780, 7781, 0}, {7782, 7783, 0}, {7784, 7785, 0}, {7786, 7787, 0}, {7788, 7789, 0}, {7790, 7791, 0}, {7792, 7793, 0}, {7794, 7795, 0}, {7796, 7797, 0}, {7798, 7799, 0}, {7800, 7801, 0}, {7802, 7803, 0}, {7804, 7805, 0}, {7806, 7807, 0}, {7808, 7809, 0}, {7810, 7811, 0}, {7812, 7813, 0}, {7814, 7815, 0}, {7816, 7817, 0}, {7818, 7819, 0}, {7820, 7821, 0}, {7822, 7823, 0}, {7824, 7825, 0}, {7826, 7827, 0}, {7828, 7829, 0}, {7838, 223, 0}, {7840, 7841, 0}, {7842, 7843, 0}, {7844, 7845, 0}, {7846, 7847, 0}, {7848, 7849, 0}, {7850, 7851, 0}, {7852, 7853, 0}, {7854, 7855, 0}, {7856, 7857, 0}, {7858, 7859, 0}, {7860, 7861, 0}, {7862, 7863, 0}, {7864, 7865, 0}, {7866, 7867, 0}, {7868, 7869, 0}, {7870, 7871, 0}, {7872, 7873, 0}, {7874, 7875, 0}, {7876, 7877, 0}, {7878, 7879, 0}, {7880, 7881, 0}, {7882, 7883, 0}, {7884, 7885, 0}, {7886, 7887, 0}, {7888, 7889, 0}, {7890, 7891, 0}, {7892, 7893, 0}, {7894, 7895, 0}, {7896, 7897, 0}, {7898, 7899, 0}, {7900, 7901, 0}, {7902, 7903, 0}, {7904, 7905, 0}, {7906, 7907, 0}, {7908, 7909, 0}, {7910, 7911, 0}, {7912, 7913, 0}, {7914, 7915, 0}, {7916, 7917, 0}, {7918, 7919, 0}, {7920, 7921, 0}, {7922, 7923, 0}, {7924, 7925, 0}, {7926, 7927, 0}, {7928, 7929, 0}, {7930, 7931, 0}, {7932, 7933, 0}, {7934, 7935, 0}, {7944, 7936, 0}, {7945, 7937, 0}, {7946, 7938, 0}, {7947, 7939, 0}, {7948, 7940, 0}, {7949, 7941, 0}, {7950, 7942, 0}, {7951, 7943, 0}, {7960, 7952, 0}, {7961, 7953, 0}, {7962, 7954, 0}, {7963, 7955, 0}, {7964, 7956, 0}, {7965, 7957, 0}, {7976, 7968, 0}, {7977, 7969, 0}, {7978, 7970, 0}, {7979, 7971, 0}, {7980, 7972, 0}, {7981, 7973, 0}, {7982, 7974, 0}, {7983, 7975, 0}, {7992, 7984, 0}, {7993, 7985, 0}, {7994, 7986, 0}, {7995, 7987, 0}, {7996, 7988, 0}, {7997, 7989, 0}, {7998, 7990, 0}, {7999, 7991, 0}, {8008, 8000, 0}, {8009, 8001, 0}, {8010, 8002, 0}, {8011, 8003, 0}, {8012, 8004, 0}, {8013, 8005, 0}, {8025, 8017, 0}, {8027, 8019, 0}, {8029, 8021, 0}, {8031, 8023, 0}, {8040, 8032, 0}, {8041, 8033, 0}, {8042, 8034, 0}, {8043, 8035, 0}, {8044, 8036, 0}, {8045, 8037, 0}, {8046, 8038, 0}, {8047, 8039, 0}, {8072, 8064, 0}, {8073, 8065, 0}, {8074, 8066, 0}, {8075, 8067, 0}, {8076, 8068, 0}, {8077, 8069, 0}, {8078, 8070, 0}, {8079, 8071, 0}, {8088, 8080, 0}, {8089, 8081, 0}, {8090, 8082, 0}, {8091, 8083, 0}, {8092, 8084, 0}, {8093, 8085, 0}, {8094, 8086, 0}, {8095, 8087, 0}, {8104, 8096, 0}, {8105, 8097, 0}, {8106, 8098, 0}, {8107, 8099, 0}, {8108, 8100, 0}, {8109, 8101, 0}, {8110, 8102, 0}, {8111, 8103, 0}, {8120, 8112, 0}, {8121, 8113, 0}, {8122, 8048, 0}, {8123, 8049, 0}, {8124, 8115, 0}, {8136, 8050, 0}, {8137, 8051, 0}, {8138, 8052, 0}, {8139, 8053, 0}, {8140, 8131, 0}, {8152, 8144, 0}, {8153, 8145, 0}, {8154, 8054, 0}, {8155, 8055, 0}, {8168, 8160, 0}, {8169, 8161, 0}, {8170, 8058, 0}, {8171, 8059, 0}, {8172, 8165, 0}, {8184, 8056, 0}, {8185, 8057, 0}, {8186, 8060, 0}, {8187, 8061, 0}, {8188, 8179, 0}, {8486, 969, 0}, {8490, 107, 0}, {8491, 229, 0}, {8498, 8526, 0}, {8544, 8560, 0}, {8545, 8561, 0}, {8546, 8562, 0}, {8547, 8563, 0}, {8548, 8564, 0}, {8549, 8565, 0}, {8550, 8566, 0}, {8551, 8567, 0}, {8552, 8568, 0}, {8553, 8569, 0}, {8554, 8570, 0}, {8555, 8571, 0}, {8556, 8572, 0}, {8557, 8573, 0}, {8558, 8574, 0}, {8559, 8575, 0}, {8579, 8580, 0}, {9398, 9424, 0}, {9399, 9425, 0}, {9400, 9426, 0}, {9401, 9427, 0}, {9402, 9428, 0}, {9403, 9429, 0}, {9404, 9430, 0}, {9405, 9431, 0}, {9406, 9432, 0}, {9407, 9433, 0}, {9408, 9434, 0}, {9409, 9435, 0}, {9410, 9436, 0}, {9411, 9437, 0}, {9412, 9438, 0}, {9413, 9439, 0}, {9414, 9440, 0}, {9415, 9441, 0}, {9416, 9442, 0}, {9417, 9443, 0}, {9418, 9444, 0}, {9419, 9445, 0}, {9420, 9446, 0}, {9421, 9447, 0}, {9422, 9448, 0}, {9423, 9449, 0}, {11264, 11312, 0}, {11265, 11313, 0}, {11266, 11314, 0}, {11267, 11315, 0}, {11268, 11316, 0}, {11269, 11317, 0}, {11270, 11318, 0}, {11271, 11319, 0}, {11272, 11320, 0}, {11273, 11321, 0}, {11274, 11322, 0}, {11275, 11323, 0}, {11276, 11324, 0}, {11277, 11325, 0}, {11278, 11326, 0}, {11279, 11327, 0}, {11280, 11328, 0}, {11281, 11329, 0}, {11282, 11330, 0}, {11283, 11331, 0}, {11284, 11332, 0}, {11285, 11333, 0}, {11286, 11334, 0}, {11287, 11335, 0}, {11288, 11336, 0}, {11289, 11337, 0}, {11290, 11338, 0}, {11291, 11339, 0}, {11292, 11340, 0}, {11293, 11341, 0}, {11294, 11342, 0}, {11295, 11343, 0}, {11296, 11344, 0}, {11297, 11345, 0}, {11298, 11346, 0}, {11299, 11347, 0}, {11300, 11348, 0}, {11301, 11349, 0}, {11302, 11350, 0}, {11303, 11351, 0}, {11304, 11352, 0}, {11305, 11353, 0}, {11306, 11354, 0}, {11307, 11355, 0}, {11308, 11356, 0}, {11309, 11357, 0}, {11310, 11358, 0}, {11311, 11359, 0}, {11360, 11361, 0}, {11362, 619, 0}, {11363, 7549, 0}, {11364, 637, 0}, {11367, 11368, 0}, {11369, 11370, 0}, {11371, 11372, 0}, {11373, 593, 0}, {11374, 625, 0}, {11375, 592, 0}, {11376, 594, 0}, {11378, 11379, 0}, {11381, 11382, 0}, {11390, 575, 0}, {11391, 576, 0}, {11392, 11393, 0}, {11394, 11395, 0}, {11396, 11397, 0}, {11398, 11399, 0}, {11400, 11401, 0}, {11402, 11403, 0}, {11404, 11405, 0}, {11406, 11407, 0}, {11408, 11409, 0}, {11410, 11411, 0}, {11412, 11413, 0}, {11414, 11415, 0}, {11416, 11417, 0}, {11418, 11419, 0}, {11420, 11421, 0}, {11422, 11423, 0}, {11424, 11425, 0}, {11426, 11427, 0}, {11428, 11429, 0}, {11430, 11431, 0}, {11432, 11433, 0}, {11434, 11435, 0}, {11436, 11437, 0}, {11438, 11439, 0}, {11440, 11441, 0}, {11442, 11443, 0}, {11444, 11445, 0}, {11446, 11447, 0}, {11448, 11449, 0}, {11450, 11451, 0}, {11452, 11453, 0}, {11454, 11455, 0}, {11456, 11457, 0}, {11458, 11459, 0}, {11460, 11461, 0}, {11462, 11463, 0}, {11464, 11465, 0}, {11466, 11467, 0}, {11468, 11469, 0}, {11470, 11471, 0}, {11472, 11473, 0}, {11474, 11475, 0}, {11476, 11477, 0}, {11478, 11479, 0}, {11480, 11481, 0}, {11482, 11483, 0}, {11484, 11485, 0}, {11486, 11487, 0}, {11488, 11489, 0}, {11490, 11491, 0}, {11499, 11500, 0}, {11501, 11502, 0}, {11506, 11507, 0}, {42560, 42561, 0}, {42562, 42563, 0}, {42564, 42565, 0}, {42566, 42567, 0}, {42568, 42569, 0}, {42570, 42571, 0}, {42572, 42573, 0}, {42574, 42575, 0}, {42576, 42577, 0}, {42578, 42579, 0}, {42580, 42581, 0}, {42582, 42583, 0}, {42584, 42585, 0}, {42586, 42587, 0}, {42588, 42589, 0}, {42590, 42591, 0}, {42592, 42593, 0}, {42594, 42595, 0}, {42596, 42597, 0}, {42598, 42599, 0}, {42600, 42601, 0}, {42602, 42603, 0}, {42604, 42605, 0}, {42624, 42625, 0}, {42626, 42627, 0}, {42628, 42629, 0}, {42630, 42631, 0}, {42632, 42633, 0}, {42634, 42635, 0}, {42636, 42637, 0}, {42638, 42639, 0}, {42640, 42641, 0}, {42642, 42643, 0}, {42644, 42645, 0}, {42646, 42647, 0}, {42648, 42649, 0}, {42650, 42651, 0}, {42786, 42787, 0}, {42788, 42789, 0}, {42790, 42791, 0}, {42792, 42793, 0}, {42794, 42795, 0}, {42796, 42797, 0}, {42798, 42799, 0}, {42802, 42803, 0}, {42804, 42805, 0}, {42806, 42807, 0}, {42808, 42809, 0}, {42810, 42811, 0}, {42812, 42813, 0}, {42814, 42815, 0}, {42816, 42817, 0}, {42818, 42819, 0}, {42820, 42821, 0}, {42822, 42823, 0}, {42824, 42825, 0}, {42826, 42827, 0}, {42828, 42829, 0}, {42830, 42831, 0}, {42832, 42833, 0}, {42834, 42835, 0}, {42836, 42837, 0}, {42838, 42839, 0}, {42840, 42841, 0}, {42842, 42843, 0}, {42844, 42845, 0}, {42846, 42847, 0}, {42848, 42849, 0}, {42850, 42851, 0}, {42852, 42853, 0}, {42854, 42855, 0}, {42856, 42857, 0}, {42858, 42859, 0}, {42860, 42861, 0}, {42862, 42863, 0}, {42873, 42874, 0}, {42875, 42876, 0}, {42877, 7545, 0}, {42878, 42879, 0}, {42880, 42881, 0}, {42882, 42883, 0}, {42884, 42885, 0}, {42886, 42887, 0}, {42891, 42892, 0}, {42893, 613, 0}, {42896, 42897, 0}, {42898, 42899, 0}, {42902, 42903, 0}, {42904, 42905, 0}, {42906, 42907, 0}, {42908, 42909, 0}, {42910, 42911, 0}, {42912, 42913, 0}, {42914, 42915, 0}, {42916, 42917, 0}, {42918, 42919, 0}, {42920, 42921, 0}, {42922, 614, 0}, {42923, 604, 0}, {42924, 609, 0}, {42925, 620, 0}, {42926, 618, 0}, {42928, 670, 0}, {42929, 647, 0}, {42930, 669, 0}, {42931, 43859, 0}, {42932, 42933, 0}, {42934, 42935, 0}, {42936, 42937, 0}, {42938, 42939, 0}, {42940, 42941, 0}, {42942, 42943, 0}, {42944, 42945, 0}, {42946, 42947, 0}, {42948, 42900, 0}, {42949, 642, 0}, {42950, 7566, 0}, {42951, 42952, 0}, {42953, 42954, 0}, {42955, 612, 0}, {42956, 42957, 0}, {42960, 42961, 0}, {42966, 42967, 0}, {42968, 42969, 0}, {42970, 42971, 0}, {42972, 411, 0}, {42997, 42998, 0}, {65313, 65345, 0}, {65314, 65346, 0}, {65315, 65347, 0}, {65316, 65348, 0}, {65317, 65349, 0}, {65318, 65350, 0}, {65319, 65351, 0}, {65320, 65352, 0}, {65321, 65353, 0}, {65322, 65354, 0}, {65323, 65355, 0}, {65324, 65356, 0}, {65325, 65357, 0}, {65326, 65358, 0}, {65327, 65359, 0}, {65328, 65360, 0}, {65329, 65361, 0}, {65330, 65362, 0}, {65331, 65363, 0}, {65332, 65364, 0}, {65333, 65365, 0}, {65334, 65366, 0}, {65335, 65367, 0}, {65336, 65368, 0}, {65337, 65369, 0}, {65338, 65370, 0}, {66560, 66600, 0}, {66561, 66601, 0}, {66562, 66602, 0}, {66563, 66603, 0}, {66564, 66604, 0}, {66565, 66605, 0}, {66566, 66606, 0}, {66567, 66607, 0}, {66568, 66608, 0}, {66569, 66609, 0}, {66570, 66610, 0}, {66571, 66611, 0}, {66572, 66612, 0}, {66573, 66613, 0}, {66574, 66614, 0}, {66575, 66615, 0}, {66576, 66616, 0}, {66577, 66617, 0}, {66578, 66618, 0}, {66579, 66619, 0}, {66580, 66620, 0}, {66581, 66621, 0}, {66582, 66622, 0}, {66583, 66623, 0}, {66584, 66624, 0}, {66585, 66625, 0}, {66586, 66626, 0}, {66587, 66627, 0}, {66588, 66628, 0}, {66589, 66629, 0}, {66590, 66630, 0}, {66591, 66631, 0}, {66592, 66632, 0}, {66593, 66633, 0}, {66594, 66634, 0}, {66595, 66635, 0}, {66596, 66636, 0}, {66597, 66637, 0}, {66598, 66638, 0}, {66599, 66639, 0}, {66736, 66776, 0}, {66737, 66777, 0}, {66738, 66778, 0}, {66739, 66779, 0}, {66740, 66780, 0}, {66741, 66781, 0}, {66742, 66782, 0}, {66743, 66783, 0}, {66744, 66784, 0}, {66745, 66785, 0}, {66746, 66786, 0}, {66747, 66787, 0}, {66748, 66788, 0}, {66749, 66789, 0}, {66750, 66790, 0}, {66751, 66791, 0}, {66752, 66792, 0}, {66753, 66793, 0}, {66754, 66794, 0}, {66755, 66795, 0}, {66756, 66796, 0}, {66757, 66797, 0}, {66758, 66798, 0}, {66759, 66799, 0}, {66760, 66800, 0}, {66761, 66801, 0}, {66762, 66802, 0}, {66763, 66803, 0}, {66764, 66804, 0}, {66765, 66805, 0}, {66766, 66806, 0}, {66767, 66807, 0}, {66768, 66808, 0}, {66769, 66809, 0}, {66770, 66810, 0}, {66771, 66811, 0}, {66928, 66967, 0}, {66929, 66968, 0}, {66930, 66969, 0}, {66931, 66970, 0}, {66932, 66971, 0}, {66933, 66972, 0}, {66934, 66973, 0}, {66935, 66974, 0}, {66936, 66975, 0}, {66937, 66976, 0}, {66938, 66977, 0}, {66940, 66979, 0}, {66941, 66980, 0}, {66942, 66981, 0}, {66943, 66982, 0}, {66944, 66983, 0}, {66945, 66984, 0}, {66946, 66985, 0}, {66947, 66986, 0}, {66948, 66987, 0}, {66949, 66988, 0}, {66950, 66989, 0}, {66951, 66990, 0}, {66952, 66991, 0}, {66953, 66992, 0}, {66954, 66993, 0}, {66956, 66995, 0}, {66957, 66996, 0}, {66958, 66997, 0}, {66959, 66998, 0}, {66960, 66999, 0}, {66961, 67000, 0}, {66962, 67001, 0}, {66964, 67003, 0}, {66965, 67004, 0}, {68736, 68800, 0}, {68737, 68801, 0}, {68738, 68802, 0}, {68739, 68803, 0}, {68740, 68804, 0}, {68741, 68805, 0}, {68742, 68806, 0}, {68743, 68807, 0}, {68744, 68808, 0}, {68745, 68809, 0}, {68746, 68810, 0}, {68747, 68811, 0}, {68748, 68812, 0}, {68749, 68813, 0}, {68750, 68814, 0}, {68751, 68815, 0}, {68752, 68816, 0}, {68753, 68817, 0}, {68754, 68818, 0}, {68755, 68819, 0}, {68756, 68820, 0}, {68757, 68821, 0}, {68758, 68822, 0}, {68759, 68823, 0}, {68760, 68824, 0}, {68761, 68825, 0}, {68762, 68826, 0}, {68763, 68827, 0}, {68764, 68828, 0}, {68765, 68829, 0}, {68766, 68830, 0}, {68767, 68831, 0}, {68768, 68832, 0}, {68769, 68833, 0}, {68770, 68834, 0}, {68771, 68835, 0}, {68772, 68836, 0}, {68773, 68837, 0}, {68774, 68838, 0}, {68775, 68839, 0}, {68776, 68840, 0}, {68777, 68841, 0}, {68778, 68842, 0}, {68779, 68843, 0}, {68780, 68844, 0}, {68781, 68845, 0}, {68782, 68846, 0}, {68783, 68847, 0}, {68784, 68848, 0}, {68785, 68849, 0}, {68786, 68850, 0}, {68944, 68976, 0}, {68945, 68977, 0}, {68946, 68978, 0}, {68947, 68979, 0}, {68948, 68980, 0}, {68949, 68981, 0}, {68950, 68982, 0}, {68951, 68983, 0}, {68952, 68984, 0}, {68953, 68985, 0}, {68954, 68986, 0}, {68955, 68987, 0}, {68956, 68988, 0}, {68957, 68989, 0}, {68958, 68990, 0}, {68959, 68991, 0}, {68960, 68992, 0}, {68961, 68993, 0}, {68962, 68994, 0}, {68963, 68995, 0}, {68964, 68996, 0}, {68965, 68997, 0}, {71840, 71872, 0}, {71841, 71873, 0}, {71842, 71874, 0}, {71843, 71875, 0}, {71844, 71876, 0}, {71845, 71877, 0}, {71846, 71878, 0}, {71847, 71879, 0}, {71848, 71880, 0}, {71849, 71881, 0}, {71850, 71882, 0}, {71851, 71883, 0}, {71852, 71884, 0}, {71853, 71885, 0}, {71854, 71886, 0}, {71855, 71887, 0}, {71856, 71888, 0}, {71857, 71889, 0}, {71858, 71890, 0}, {71859, 71891, 0}, {71860, 71892, 0}, {71861, 71893, 0}, {71862, 71894, 0}, {71863, 71895, 0}, {71864, 71896, 0}, {71865, 71897, 0}, {71866, 71898, 0}, {71867, 71899, 0}, {71868, 71900, 0}, {71869, 71901, 0}, {71870, 71902, 0}, {71871, 71903, 0}, {93760, 93792, 0}, {93761, 93793, 0}, {93762, 93794, 0}, {93763, 93795, 0}, {93764, 93796, 0}, {93765, 93797, 0}, {93766, 93798, 0}, {93767, 93799, 0}, {93768, 93800, 0}, {93769, 93801, 0}, {93770, 93802, 0}, {93771, 93803, 0}, {93772, 93804, 0}, {93773, 93805, 0}, {93774, 93806, 0}, {93775, 93807, 0}, {93776, 93808, 0}, {93777, 93809, 0}, {93778, 93810, 0}, {93779, 93811, 0}, {93780, 93812, 0}, {93781, 93813, 0}, {93782, 93814, 0}, {93783, 93815, 0}, {93784, 93816, 0}, {93785, 93817, 0}, {93786, 93818, 0}, {93787, 93819, 0}, {93788, 93820, 0}, {93789, 93821, 0}, {93790, 93822, 0}, {93791, 93823, 0}, {125184, 125218, 0}, {125185, 125219, 0}, {125186, 125220, 0}, {125187, 125221, 0}, {125188, 125222, 0}, {125189, 125223, 0}, {125190, 125224, 0}, {125191, 125225, 0}, {125192, 125226, 0}, {125193, 125227, 0}, {125194, 125228, 0}, {125195, 125229, 0}, {125196, 125230, 0}, {125197, 125231, 0}, {125198, 125232, 0}, {125199, 125233, 0}, {125200, 125234, 0}, {125201, 125235, 0}, {125202, 125236, 0}, {125203, 125237, 0}, {125204, 125238, 0}, {125205, 125239, 0}, {125206, 125240, 0}, {125207, 125241, 0}, {125208, 125242, 0}, {125209, 125243, 0}, {125210, 125244, 0}, {125211, 125245, 0}, {125212, 125246, 0}, {125213, 125247, 0}, {125214, 125248, 0}, {125215, 125249, 0}, {125216, 125250, 0}, {125217, 125251, 0}};
static str s$0 = {(const uint8_t *)"\012", 1, NULL};
static str s$1 = {(const uint8_t *)" ", 1, NULL};
static str s$2 = {(const uint8_t *)"/", 1, NULL};
static str s$3 = {(const uint8_t *)"/state/", 7, NULL};
static str s$4 = {(const uint8_t *)"%", 1, NULL};
static str s$5 = {(const uint8_t *)" -1 ", 4, NULL};
static str s$6 = {(const uint8_t *)"/state", 6, NULL};
static str s$7 = {(const uint8_t *)"First look at ", 14, NULL};
static str s$8 = {(const uint8_t *)": ", 2, NULL};
static str s$9 = {(const uint8_t *)" files. Changes show from the next look on.", 43, NULL};
static str s$10 = {(const uint8_t *)"/diary", 6, NULL};
static str s$11 = {(const uint8_t *)"/diary/", 7, NULL};
static str s$12 = {(const uint8_t *)"-", 1, NULL};
static str s$13 = {(const uint8_t *)"", 0, NULL};
static str s$14 = {(const uint8_t *)" GB", 3, NULL};
static str s$15 = {(const uint8_t *)" MB", 3, NULL};
static str s$16 = {(const uint8_t *)" kB", 3, NULL};
static str s$17 = {(const uint8_t *)" minutes", 8, NULL};
static str s$18 = {(const uint8_t *)" hours", 6, NULL};
static str s$19 = {(const uint8_t *)" days", 5, NULL};
static str s$20 = {(const uint8_t *)"~", 1, NULL};
static str s$21 = {(const uint8_t *)" ... ", 5, NULL};
static str s$22 = {(const uint8_t *)"Changes in the last ", 20, NULL};
static str s$23 = {(const uint8_t *)"  none", 6, NULL};
static str s$24 = {(const uint8_t *)"size", 4, NULL};
static str s$25 = {(const uint8_t *)"new", 3, NULL};
static str s$26 = {(const uint8_t *)"gone", 4, NULL};
static str s$27 = {(const uint8_t *)"changed", 7, NULL};
static str s$28 = {(const uint8_t *)"  folder", 8, NULL};
static str s$29 = {(const uint8_t *)"  ", 2, NULL};
static str s$30 = {(const uint8_t *)" and ", 5, NULL};
static str s$31 = {(const uint8_t *)" more folders with smaller changes", 34, NULL};
static str s$32 = {(const uint8_t *)" of the ", 8, NULL};
static str s$33 = {(const uint8_t *)" files that are gone seem to have moved: one with the same name and size is new elsewhere.", 90, NULL};
static str s$34 = {(const uint8_t *)"Gone", 4, NULL};
static str s$35 = {(const uint8_t *)"New", 3, NULL};
static str s$36 = {(const uint8_t *)", largest first", 15, NULL};
static str s$37 = {(const uint8_t *)"files right here", 16, NULL};
static str s$38 = {(const uint8_t *)" in ", 4, NULL};
static str s$39 = {(const uint8_t *)"#", 1, NULL};
static str s$40 = {(const uint8_t *)" folders could not be read, so this is not everything.", 54, NULL};
static str s$41 = {(const uint8_t *)"/a/b", 4, NULL};
static str s$42 = {(const uint8_t *)"/a", 2, NULL};
static str s$43 = {(const uint8_t *)"/ab", 3, NULL};
static str s$44 = {(const uint8_t *)"/x/a", 4, NULL};
static str s$45 = {(const uint8_t *)"/x/b", 4, NULL};
static str s$46 = {(const uint8_t *)"/x/c", 4, NULL};
static str s$47 = {(const uint8_t *)"/x/shut/d", 9, NULL};
static str s$48 = {(const uint8_t *)"/x/new", 6, NULL};
static str s$49 = {(const uint8_t *)"/x/shut", 7, NULL};
static str s$50 = {(const uint8_t *)"2 -1 /x/b", 9, NULL};
static str s$51 = {(const uint8_t *)"3 3 /x/c", 8, NULL};
static str s$52 = {(const uint8_t *)"-1 5 /x/new", 11, NULL};
static str s$53 = {(const uint8_t *)"-2.5 GB", 7, NULL};
static str s$54 = {(const uint8_t *)"4 kB", 4, NULL};
static str s$55 = {(const uint8_t *)"10 minutes", 10, NULL};
static str s$56 = {(const uint8_t *)"25 hours", 8, NULL};
static str s$57 = {(const uint8_t *)"10 days", 7, NULL};
static str s$58 = {(const uint8_t *)"/h/P/a/b/c/d", 12, NULL};
static str s$59 = {(const uint8_t *)"/h/P", 4, NULL};
static str s$60 = {(const uint8_t *)"/h/P/a/b", 8, NULL};
static str s$61 = {(const uint8_t *)"/h/P/a", 6, NULL};
static str s$62 = {(const uint8_t *)"/.git/HEAD", 10, NULL};
static str s$63 = {(const uint8_t *)"/.git", 5, NULL};
static str s$64 = {(const uint8_t *)"gitdir: /", 9, NULL};
static str s$65 = {(const uint8_t *)"/worktrees/", 11, NULL};
static str s$66 = {(const uint8_t *)"gitdir: ", 8, NULL};
static str s$67 = {(const uint8_t *)"md txt csv pdf doc docx odt rtf pages xls xlsx numbers ppt pptx key", 67, NULL};
static str s$68 = {(const uint8_t *)"node_modules .git .venv venv site-packages .next build dist", 59, NULL};
static str s$69 = {(const uint8_t *)".", 1, NULL};
static str s$70 = {(const uint8_t *)".dist-info", 10, NULL};
static str s$71 = {(const uint8_t *)" times, ", 8, NULL};
static str s$72 = {(const uint8_t *)" each\012", 6, NULL};
static str s$73 = {(const uint8_t *)" documents with ", 16, NULL};
static str s$74 = {(const uint8_t *)" different contents. Exact copies: ", 35, NULL};
static str s$75 = {(const uint8_t *)", which take ", 13, NULL};
static str s$76 = {(const uint8_t *)"Could not be read, so missing here: ", 36, NULL};
static str s$77 = {(const uint8_t *)"documents", 9, NULL};
static str s$78 = {(const uint8_t *)"elsewhere", 9, NULL};
static str s$79 = {(const uint8_t *)"twice here", 10, NULL};
static str s$80 = {(const uint8_t *)"    ", 4, NULL};
static str s$81 = {(const uint8_t *)" of them in ", 12, NULL};
static str s$82 = {(const uint8_t *)"  and ", 6, NULL};
static str s$83 = {(const uint8_t *)" more folders", 13, NULL};
static str s$84 = {(const uint8_t *)"\012These are working copies of the same Git project. What they share is there on purpose, and does not count above.", 113, NULL};
static str s$85 = {(const uint8_t *)"  of  ", 6, NULL};
static str s$86 = {(const uint8_t *)"/copies.txt", 11, NULL};
static str s$87 = {(const uint8_t *)"\012Every one with its places, largest first: ", 43, NULL};
static str s$88 = {(const uint8_t *)"/h/P/w", 6, NULL};
static str s$89 = {(const uint8_t *)"/h/P/z", 6, NULL};
static str s$90 = {(const uint8_t *)"/h/P/w/x/y.md", 13, NULL};
static str s$91 = {(const uint8_t *)"/h/P/s/t/u/v.md", 15, NULL};
static str s$92 = {(const uint8_t *)"/h/P/s/t", 8, NULL};
static str s$93 = {(const uint8_t *)"/h/P/s", 6, NULL};
static str s$94 = {(const uint8_t *)"/w", 2, NULL};
static str s$95 = {(const uint8_t *)"/a/1.md", 7, NULL};
static str s$96 = {(const uint8_t *)"/w/1.md", 7, NULL};
static str s$97 = {(const uint8_t *)"/a/2.md", 7, NULL};
static str s$98 = {(const uint8_t *)"/b/1.md", 7, NULL};
static str s$99 = {(const uint8_t *)"/b", 2, NULL};
static str s$100 = {(const uint8_t *)"claude", 6, NULL};
static str s$101 = {(const uint8_t *)"Claude Code", 11, NULL};
static str s$102 = {(const uint8_t *)"codex", 5, NULL};
static str s$103 = {(const uint8_t *)"Codex", 5, NULL};
static str s$104 = {(const uint8_t *)"opencode", 8, NULL};
static str s$105 = {(const uint8_t *)"OpenCode", 8, NULL};
static str s$106 = {(const uint8_t *)"hermes", 6, NULL};
static str s$107 = {(const uint8_t *)"Hermes", 6, NULL};
static str s$108 = {(const uint8_t *)"gemini", 6, NULL};
static str s$109 = {(const uint8_t *)"Gemini", 6, NULL};
static str s$110 = {(const uint8_t *)"language_server", 15, NULL};
static str s$111 = {(const uint8_t *)"Antigravity", 11, NULL};
static str s$112 = {(const uint8_t *)"llama-server", 12, NULL};
static str s$113 = {(const uint8_t *)"local model", 11, NULL};
static str s$114 = {(const uint8_t *)"p", 1, NULL};
static str s$115 = {(const uint8_t *)"c", 1, NULL};
static str s$116 = {(const uint8_t *)"f", 1, NULL};
static str s$117 = {(const uint8_t *)"n/", 2, NULL};
static str s$118 = {(const uint8_t *)"/seats", 6, NULL};
static str s$119 = {(const uint8_t *)"the name of a seat cannot be empty, contain / or start with a dot", 65, NULL};
static str s$120 = {(const uint8_t *)"say what you are doing, so that the others know", 47, NULL};
static str s$121 = {(const uint8_t *)" already has a seat in ", 23, NULL};
static str s$122 = {(const uint8_t *)": take another name, or leave that seat first if it is yours", 60, NULL};
static str s$123 = {(const uint8_t *)"/seats/", 7, NULL};
static str s$124 = {(const uint8_t *)"nobody called ", 14, NULL};
static str s$125 = {(const uint8_t *)" has a seat", 11, NULL};
static str s$126 = {(const uint8_t *)" (maybe gone: no news since)", 28, NULL};
static str s$127 = {(const uint8_t *)", ", 2, NULL};
static str s$128 = {(const uint8_t *)" ago", 4, NULL};
static str s$129 = {(const uint8_t *)"cwd", 3, NULL};
static str s$130 = {(const uint8_t *)"AIs that are running, and the folder they work in", 49, NULL};
static str s$131 = {(const uint8_t *)"(does not say where)", 20, NULL};
static str s$132 = {(const uint8_t *)"process  ", 9, NULL};
static str s$133 = {(const uint8_t *)"processes", 9, NULL};
static str s$134 = {(const uint8_t *)"\012Seats", 6, NULL};
static str s$135 = {(const uint8_t *)"  none taken", 12, NULL};
static str s$136 = {(const uint8_t *)" file", 5, NULL};
static str s$137 = {(const uint8_t *)"s", 1, NULL};
static str s$138 = {(const uint8_t *)"  files changed in the last hour: ", 34, NULL};
static str s$139 = {(const uint8_t *)"  folders inside that could not be read, so nobody knows what is in there: ", 75, NULL};
static str s$140 = {(const uint8_t *)": a single file", 15, NULL};
static str s$141 = {(const uint8_t *)"  changed in the last hour", 26, NULL};
static str s$142 = {(const uint8_t *)" has something in here open (", 29, NULL};
static str s$143 = {(const uint8_t *)"process", 7, NULL};
static str s$144 = {(const uint8_t *)"), such as ", 11, NULL};
static str s$145 = {(const uint8_t *)"  seat: ", 8, NULL};
static str s$146 = {(const uint8_t *)"In use. Ask before you delete it.", 33, NULL};
static str s$147 = {(const uint8_t *)"No sign of use right now. That does not mean that nobody needs it.", 66, NULL};
static str s$148 = {(const uint8_t *)"p12\012cclaude\012fcwd\012n/h/P\012f3\012n/h/P/a b.txt\012f4\012nlocalhost:80\012p13\012cclaude\012fcwd\012n/h/P\012p9\012cvim\012f5\012n/h/x\012", 97, NULL};
static str s$149 = {(const uint8_t *)"3", 1, NULL};
static str s$150 = {(const uint8_t *)"/h/P/a b.txt", 12, NULL};
static str s$151 = {(const uint8_t *)"vim", 3, NULL};
static str s$152 = {(const uint8_t *)"look", 4, NULL};
static str s$153 = {(const uint8_t *)"changes", 7, NULL};
static str s$154 = {(const uint8_t *)"/folders", 8, NULL};
static str s$155 = {(const uint8_t *)"big", 3, NULL};
static str s$156 = {(const uint8_t *)"copies", 6, NULL};
static str s$157 = {(const uint8_t *)"sit", 3, NULL};
static str s$158 = {(const uint8_t *)"leave", 5, NULL};
static str s$159 = {(const uint8_t *)"who", 3, NULL};
static str s$160 = {(const uint8_t *)"/dev/stdin", 10, NULL};
static str s$161 = {(const uint8_t *)"check", 5, NULL};
static str s$162 = {(const uint8_t *)"strandline: ", 12, NULL};
typedef struct ValueError_ ValueError_;
typedef struct IoError_ IoError_;
typedef struct disk$File_ disk$File_;
typedef struct disk$Change_ disk$Change_;
typedef struct disk$Group_ disk$Group_;
typedef struct copies$Document_ copies$Document_;
typedef struct copies$Place_ copies$Place_;
typedef struct seats$Use_ seats$Use_;
typedef struct seats$Seat_ seats$Seat_;
typedef struct tuple3$str$i64$i64 tuple3$str$i64$i64;
typedef struct tuple2$dict$str$disk$Change_$i64 tuple2$dict$str$disk$Change_$i64;
typedef struct tuple2$i64$str tuple2$i64$str;
typedef struct tuple3$i64$i64$str tuple3$i64$i64$str;
typedef struct tuple2$list$list$i64$i64 tuple2$list$list$i64$i64;
typedef struct tuple2$str$str tuple2$str$str;
typedef struct option$str option$str;
typedef struct tuple2$str$i64 tuple2$str$i64;
typedef struct tuple2$tuple2$str$str$i64 tuple2$tuple2$str$str$i64;
DICT_TYPE(dict$str$i64);
typedef struct { disk$File_ *data; int64_t len, cap; } list$disk$File_;
typedef struct { tuple3$str$i64$i64 *data; int64_t len, cap; } list$tuple3$str$i64$i64;
DICT_TYPE(dict$str$disk$Change_);
DICT_TYPE(dict$str$disk$Group_);
typedef struct { tuple2$i64$str *data; int64_t len, cap; } list$tuple2$i64$str;
typedef struct { tuple3$i64$i64$str *data; int64_t len, cap; } list$tuple3$i64$i64$str;
DICT_TYPE(dict$str$bool);
DICT_TYPE(dict$str$str);
typedef struct { copies$Document_ *data; int64_t len, cap; } list$copies$Document_;
typedef struct { int64_t *data; int64_t len, cap; } list$i64;
typedef struct { list$i64 *data; int64_t len, cap; } list$list$i64;
DICT_TYPE(dict$str$list$i64);
DICT_TYPE(dict$str$copies$Place_);
typedef struct { tuple2$str$str *data; int64_t len, cap; } list$tuple2$str$str;
typedef struct { seats$Use_ *data; int64_t len, cap; } list$seats$Use_;
typedef struct { seats$Seat_ *data; int64_t len, cap; } list$seats$Seat_;
typedef struct { tuple2$str$i64 *data; int64_t len, cap; } list$tuple2$str$i64;
DICT_TYPE(dict$tuple2$str$i64$bool);
DICT_TYPE(dict$tuple2$str$str$i64);
typedef struct { tuple2$tuple2$str$str$i64 *data; int64_t len, cap; } list$tuple2$tuple2$str$str$i64;
struct ValueError_ { str message_; };
struct IoError_ { str message_; };
struct disk$File_ { str path_; int64_t size_; int64_t time_; };
struct disk$Change_ { int64_t before_; int64_t after_; };
struct disk$Group_ { int64_t new_; int64_t gone_; int64_t changed_; int64_t grown_; };
struct copies$Document_ { str path_; int64_t size_; str place_; };
struct copies$Place_ { int64_t all_; int64_t elsewhere_; int64_t within_; dict$str$i64 others_; };
struct seats$Use_ { str program_; int64_t process_; str kind_; str path_; };
struct seats$Seat_ { str name_; int64_t time_; str folder_; str note_; };
struct tuple3$str$i64$i64 { str f0_; int64_t f1_; int64_t f2_; };
struct tuple2$dict$str$disk$Change_$i64 { dict$str$disk$Change_ f0_; int64_t f1_; };
struct tuple2$i64$str { int64_t f0_; str f1_; };
struct tuple3$i64$i64$str { int64_t f0_; int64_t f1_; str f2_; };
struct tuple2$list$list$i64$i64 { list$list$i64 f0_; int64_t f1_; };
struct tuple2$str$str { str f0_; str f1_; };
struct option$str { bool some; str v; };
struct tuple2$str$i64 { str f0_; int64_t f1_; };
struct tuple2$tuple2$str$str$i64 { tuple2$str$str f0_; int64_t f1_; };
static void list$str$drop(list$str *v);
static list$str list$str$clone(const list$str *v);
static list$str *list$str$set(list$str *p, list$str v);
static list$str list$str$take(list$str *p);
static void ValueError_$drop(ValueError_ *v);
static ValueError_ ValueError_$clone(const ValueError_ *v);
static ValueError_ *ValueError_$set(ValueError_ *p, ValueError_ v);
static ValueError_ ValueError_$take(ValueError_ *p);
static void IoError_$drop(IoError_ *v);
static IoError_ IoError_$clone(const IoError_ *v);
static IoError_ *IoError_$set(IoError_ *p, IoError_ v);
static IoError_ IoError_$take(IoError_ *p);
static void disk$File_$drop(disk$File_ *v);
static disk$File_ disk$File_$clone(const disk$File_ *v);
static disk$File_ *disk$File_$set(disk$File_ *p, disk$File_ v);
static disk$File_ disk$File_$take(disk$File_ *p);
static void copies$Document_$drop(copies$Document_ *v);
static copies$Document_ copies$Document_$clone(const copies$Document_ *v);
static copies$Document_ *copies$Document_$set(copies$Document_ *p, copies$Document_ v);
static copies$Document_ copies$Document_$take(copies$Document_ *p);
static void copies$Place_$drop(copies$Place_ *v);
static copies$Place_ copies$Place_$clone(const copies$Place_ *v);
static copies$Place_ *copies$Place_$set(copies$Place_ *p, copies$Place_ v);
static copies$Place_ copies$Place_$take(copies$Place_ *p);
static void dict$str$i64$drop(dict$str$i64 *v);
static dict$str$i64 dict$str$i64$clone(const dict$str$i64 *v);
static dict$str$i64 *dict$str$i64$set(dict$str$i64 *p, dict$str$i64 v);
static dict$str$i64 dict$str$i64$take(dict$str$i64 *p);
static void seats$Use_$drop(seats$Use_ *v);
static seats$Use_ seats$Use_$clone(const seats$Use_ *v);
static seats$Use_ *seats$Use_$set(seats$Use_ *p, seats$Use_ v);
static seats$Use_ seats$Use_$take(seats$Use_ *p);
static void seats$Seat_$drop(seats$Seat_ *v);
static seats$Seat_ seats$Seat_$clone(const seats$Seat_ *v);
static seats$Seat_ *seats$Seat_$set(seats$Seat_ *p, seats$Seat_ v);
static seats$Seat_ seats$Seat_$take(seats$Seat_ *p);
static void list$disk$File_$drop(list$disk$File_ *v);
static list$disk$File_ list$disk$File_$clone(const list$disk$File_ *v);
static list$disk$File_ *list$disk$File_$set(list$disk$File_ *p, list$disk$File_ v);
static list$disk$File_ list$disk$File_$take(list$disk$File_ *p);
static void list$tuple3$str$i64$i64$drop(list$tuple3$str$i64$i64 *v);
static list$tuple3$str$i64$i64 list$tuple3$str$i64$i64$clone(const list$tuple3$str$i64$i64 *v);
static list$tuple3$str$i64$i64 *list$tuple3$str$i64$i64$set(list$tuple3$str$i64$i64 *p, list$tuple3$str$i64$i64 v);
static list$tuple3$str$i64$i64 list$tuple3$str$i64$i64$take(list$tuple3$str$i64$i64 *p);
static void tuple3$str$i64$i64$drop(tuple3$str$i64$i64 *v);
static tuple3$str$i64$i64 tuple3$str$i64$i64$clone(const tuple3$str$i64$i64 *v);
static tuple3$str$i64$i64 *tuple3$str$i64$i64$set(tuple3$str$i64$i64 *p, tuple3$str$i64$i64 v);
static tuple3$str$i64$i64 tuple3$str$i64$i64$take(tuple3$str$i64$i64 *p);
static void dict$str$disk$Change_$drop(dict$str$disk$Change_ *v);
static dict$str$disk$Change_ dict$str$disk$Change_$clone(const dict$str$disk$Change_ *v);
static dict$str$disk$Change_ *dict$str$disk$Change_$set(dict$str$disk$Change_ *p, dict$str$disk$Change_ v);
static dict$str$disk$Change_ dict$str$disk$Change_$take(dict$str$disk$Change_ *p);
static void tuple2$dict$str$disk$Change_$i64$drop(tuple2$dict$str$disk$Change_$i64 *v);
static tuple2$dict$str$disk$Change_$i64 tuple2$dict$str$disk$Change_$i64$clone(const tuple2$dict$str$disk$Change_$i64 *v);
static tuple2$dict$str$disk$Change_$i64 *tuple2$dict$str$disk$Change_$i64$set(tuple2$dict$str$disk$Change_$i64 *p, tuple2$dict$str$disk$Change_$i64 v);
static tuple2$dict$str$disk$Change_$i64 tuple2$dict$str$disk$Change_$i64$take(tuple2$dict$str$disk$Change_$i64 *p);
static void dict$str$disk$Group_$drop(dict$str$disk$Group_ *v);
static dict$str$disk$Group_ dict$str$disk$Group_$clone(const dict$str$disk$Group_ *v);
static dict$str$disk$Group_ *dict$str$disk$Group_$set(dict$str$disk$Group_ *p, dict$str$disk$Group_ v);
static dict$str$disk$Group_ dict$str$disk$Group_$take(dict$str$disk$Group_ *p);
static void tuple2$i64$str$drop(tuple2$i64$str *v);
static tuple2$i64$str tuple2$i64$str$clone(const tuple2$i64$str *v);
static tuple2$i64$str *tuple2$i64$str$set(tuple2$i64$str *p, tuple2$i64$str v);
static tuple2$i64$str tuple2$i64$str$take(tuple2$i64$str *p);
static void list$tuple2$i64$str$drop(list$tuple2$i64$str *v);
static list$tuple2$i64$str list$tuple2$i64$str$clone(const list$tuple2$i64$str *v);
static list$tuple2$i64$str *list$tuple2$i64$str$set(list$tuple2$i64$str *p, list$tuple2$i64$str v);
static list$tuple2$i64$str list$tuple2$i64$str$take(list$tuple2$i64$str *p);
static void tuple3$i64$i64$str$drop(tuple3$i64$i64$str *v);
static tuple3$i64$i64$str tuple3$i64$i64$str$clone(const tuple3$i64$i64$str *v);
static tuple3$i64$i64$str *tuple3$i64$i64$str$set(tuple3$i64$i64$str *p, tuple3$i64$i64$str v);
static tuple3$i64$i64$str tuple3$i64$i64$str$take(tuple3$i64$i64$str *p);
static void list$tuple3$i64$i64$str$drop(list$tuple3$i64$i64$str *v);
static list$tuple3$i64$i64$str list$tuple3$i64$i64$str$clone(const list$tuple3$i64$i64$str *v);
static list$tuple3$i64$i64$str *list$tuple3$i64$i64$str$set(list$tuple3$i64$i64$str *p, list$tuple3$i64$i64$str v);
static list$tuple3$i64$i64$str list$tuple3$i64$i64$str$take(list$tuple3$i64$i64$str *p);
static void dict$str$bool$drop(dict$str$bool *v);
static dict$str$bool dict$str$bool$clone(const dict$str$bool *v);
static dict$str$bool *dict$str$bool$set(dict$str$bool *p, dict$str$bool v);
static dict$str$bool dict$str$bool$take(dict$str$bool *p);
static void dict$str$str$drop(dict$str$str *v);
static dict$str$str dict$str$str$clone(const dict$str$str *v);
static dict$str$str *dict$str$str$set(dict$str$str *p, dict$str$str v);
static dict$str$str dict$str$str$take(dict$str$str *p);
static void list$copies$Document_$drop(list$copies$Document_ *v);
static list$copies$Document_ list$copies$Document_$clone(const list$copies$Document_ *v);
static list$copies$Document_ *list$copies$Document_$set(list$copies$Document_ *p, list$copies$Document_ v);
static list$copies$Document_ list$copies$Document_$take(list$copies$Document_ *p);
static void list$i64$drop(list$i64 *v);
static list$i64 list$i64$clone(const list$i64 *v);
static list$i64 *list$i64$set(list$i64 *p, list$i64 v);
static list$i64 list$i64$take(list$i64 *p);
static void list$list$i64$drop(list$list$i64 *v);
static list$list$i64 list$list$i64$clone(const list$list$i64 *v);
static list$list$i64 *list$list$i64$set(list$list$i64 *p, list$list$i64 v);
static list$list$i64 list$list$i64$take(list$list$i64 *p);
static void tuple2$list$list$i64$i64$drop(tuple2$list$list$i64$i64 *v);
static tuple2$list$list$i64$i64 tuple2$list$list$i64$i64$clone(const tuple2$list$list$i64$i64 *v);
static tuple2$list$list$i64$i64 *tuple2$list$list$i64$i64$set(tuple2$list$list$i64$i64 *p, tuple2$list$list$i64$i64 v);
static tuple2$list$list$i64$i64 tuple2$list$list$i64$i64$take(tuple2$list$list$i64$i64 *p);
static void dict$str$list$i64$drop(dict$str$list$i64 *v);
static dict$str$list$i64 dict$str$list$i64$clone(const dict$str$list$i64 *v);
static dict$str$list$i64 *dict$str$list$i64$set(dict$str$list$i64 *p, dict$str$list$i64 v);
static dict$str$list$i64 dict$str$list$i64$take(dict$str$list$i64 *p);
static void dict$str$copies$Place_$drop(dict$str$copies$Place_ *v);
static dict$str$copies$Place_ dict$str$copies$Place_$clone(const dict$str$copies$Place_ *v);
static dict$str$copies$Place_ *dict$str$copies$Place_$set(dict$str$copies$Place_ *p, dict$str$copies$Place_ v);
static dict$str$copies$Place_ dict$str$copies$Place_$take(dict$str$copies$Place_ *p);
static void tuple2$str$str$drop(tuple2$str$str *v);
static tuple2$str$str tuple2$str$str$clone(const tuple2$str$str *v);
static tuple2$str$str *tuple2$str$str$set(tuple2$str$str *p, tuple2$str$str v);
static tuple2$str$str tuple2$str$str$take(tuple2$str$str *p);
static void list$tuple2$str$str$drop(list$tuple2$str$str *v);
static list$tuple2$str$str list$tuple2$str$str$clone(const list$tuple2$str$str *v);
static list$tuple2$str$str *list$tuple2$str$str$set(list$tuple2$str$str *p, list$tuple2$str$str v);
static list$tuple2$str$str list$tuple2$str$str$take(list$tuple2$str$str *p);
static void option$str$drop(option$str *v);
static option$str option$str$clone(const option$str *v);
static option$str *option$str$set(option$str *p, option$str v);
static option$str option$str$take(option$str *p);
static void list$seats$Use_$drop(list$seats$Use_ *v);
static list$seats$Use_ list$seats$Use_$clone(const list$seats$Use_ *v);
static list$seats$Use_ *list$seats$Use_$set(list$seats$Use_ *p, list$seats$Use_ v);
static list$seats$Use_ list$seats$Use_$take(list$seats$Use_ *p);
static void list$seats$Seat_$drop(list$seats$Seat_ *v);
static list$seats$Seat_ list$seats$Seat_$clone(const list$seats$Seat_ *v);
static list$seats$Seat_ *list$seats$Seat_$set(list$seats$Seat_ *p, list$seats$Seat_ v);
static list$seats$Seat_ list$seats$Seat_$take(list$seats$Seat_ *p);
static void tuple2$str$i64$drop(tuple2$str$i64 *v);
static tuple2$str$i64 tuple2$str$i64$clone(const tuple2$str$i64 *v);
static tuple2$str$i64 *tuple2$str$i64$set(tuple2$str$i64 *p, tuple2$str$i64 v);
static tuple2$str$i64 tuple2$str$i64$take(tuple2$str$i64 *p);
static void list$tuple2$str$i64$drop(list$tuple2$str$i64 *v);
static list$tuple2$str$i64 list$tuple2$str$i64$clone(const list$tuple2$str$i64 *v);
static list$tuple2$str$i64 *list$tuple2$str$i64$set(list$tuple2$str$i64 *p, list$tuple2$str$i64 v);
static list$tuple2$str$i64 list$tuple2$str$i64$take(list$tuple2$str$i64 *p);
static void dict$tuple2$str$i64$bool$drop(dict$tuple2$str$i64$bool *v);
static dict$tuple2$str$i64$bool dict$tuple2$str$i64$bool$clone(const dict$tuple2$str$i64$bool *v);
static dict$tuple2$str$i64$bool *dict$tuple2$str$i64$bool$set(dict$tuple2$str$i64$bool *p, dict$tuple2$str$i64$bool v);
static dict$tuple2$str$i64$bool dict$tuple2$str$i64$bool$take(dict$tuple2$str$i64$bool *p);
static void dict$tuple2$str$str$i64$drop(dict$tuple2$str$str$i64 *v);
static dict$tuple2$str$str$i64 dict$tuple2$str$str$i64$clone(const dict$tuple2$str$str$i64 *v);
static dict$tuple2$str$str$i64 *dict$tuple2$str$str$i64$set(dict$tuple2$str$str$i64 *p, dict$tuple2$str$str$i64 v);
static dict$tuple2$str$str$i64 dict$tuple2$str$str$i64$take(dict$tuple2$str$str$i64 *p);
static void tuple2$tuple2$str$str$i64$drop(tuple2$tuple2$str$str$i64 *v);
static tuple2$tuple2$str$str$i64 tuple2$tuple2$str$str$i64$clone(const tuple2$tuple2$str$str$i64 *v);
static tuple2$tuple2$str$str$i64 *tuple2$tuple2$str$str$i64$set(tuple2$tuple2$str$str$i64 *p, tuple2$tuple2$str$str$i64 v);
static tuple2$tuple2$str$str$i64 tuple2$tuple2$str$str$i64$take(tuple2$tuple2$str$str$i64 *p);
static void list$tuple2$tuple2$str$str$i64$drop(list$tuple2$tuple2$str$str$i64 *v);
static list$tuple2$tuple2$str$str$i64 list$tuple2$tuple2$str$str$i64$clone(const list$tuple2$tuple2$str$str$i64 *v);
static list$tuple2$tuple2$str$str$i64 *list$tuple2$tuple2$str$str$i64$set(list$tuple2$tuple2$str$str$i64 *p, list$tuple2$tuple2$str$str$i64 v);
static list$tuple2$tuple2$str$str$i64 list$tuple2$tuple2$str$str$i64$take(list$tuple2$tuple2$str$str$i64 *p);
static void ValueError_$show(rt_text *out, ValueError_ a);
static void IoError_$show(rt_text *out, IoError_ a);
static int64_t disk$now_(void);
static list$disk$File_ disk$scan_(str *restrict folder_, rt_error *raised);
static int tuple3$str$i64$i64$cmp(tuple3$str$i64$i64 a, tuple3$str$i64$i64 b);
static bool disk$inside_(str *restrict path_, str *restrict folder_);
static str disk$state_name_(str *restrict data_, str *restrict folder_);
static list$disk$File_ disk$load_(str *restrict name_, rt_error *raised);
static void disk$save_(str *restrict name_, list$disk$File_ *restrict files_, rt_error *raised);
static list$disk$File_ disk$compare_(list$disk$File_ *restrict old_, list$disk$File_ new_, list$str *restrict diary_);
static void disk$missing_(disk$File_ *restrict f_, list$str *restrict closed_, list$str *restrict diary_, list$disk$File_ *restrict kept_);
static void disk$look_(str *restrict data_, list$str *restrict folders_, rt_error *raised);
static bool list$str$has(list$str a, str b);
static tuple2$dict$str$disk$Change_$i64 disk$net_changes_(str *restrict data_, int64_t since_, rt_error *raised);
static str disk$size_text_(int64_t size_);
static str disk$ago_(int64_t seconds_);
static str disk$short_(str *restrict path_, str *restrict home_);
static str disk$place_(str *restrict path_, list$str *restrict folders_);
static void disk$show_changes_(str *restrict data_, str *restrict home_, list$str *restrict folders_, int64_t hours_, rt_error *raised);
static int tuple3$i64$i64$str$cmp(tuple3$i64$i64$str a, tuple3$i64$i64$str b);
static void disk$show_largest_(str *restrict title_, list$tuple2$i64$str *restrict files_, str *restrict home_);
static int tuple2$i64$str$cmp(tuple2$i64$str a, tuple2$i64$str b);
static void disk$show_big_(str *restrict folder_, str *restrict home_, rt_error *raised);
static void disk$test_inside_(rt_error *raised);
static void disk$test_compare_(rt_error *raised);
static bool list$str$eq(list$str a, list$str b);
static void disk$test_texts_(rt_error *raised);
static dict$str$bool copies$names_(str *restrict text_);
static dict$str$str copies$git_projects_(list$disk$File_ *restrict files_);
static str copies$place_of_(str *restrict path_, dict$str$str *restrict projects_, list$str *restrict folders_);
static list$copies$Document_ copies$documents_(list$disk$File_ *restrict files_, dict$str$str *restrict projects_, list$str *restrict folders_);
static tuple2$list$list$i64$i64 copies$same_(list$copies$Document_ *restrict docs_);
static dict$str$copies$Place_ copies$count_(list$copies$Document_ *restrict docs_, list$list$i64 *restrict groups_, dict$str$str *restrict projects_);
static bool copies$only_working_copies_(list$copies$Document_ *restrict docs_, list$i64 *restrict group_, dict$str$str *restrict projects_);
static bool copies$on_purpose_(str *restrict a_, str *restrict b_, dict$str$str *restrict projects_);
static void copies$show_copies_(str *restrict data_, str *restrict home_, list$str *restrict folders_, rt_error *raised);
static int tuple2$str$str$cmp(tuple2$str$str a, tuple2$str$str b);
static void copies$test_places_(rt_error *raised);
static void copies$test_only_working_copies_(rt_error *raised);
static void copies$test_count_(rt_error *raised);
static option$str seats$ai_(str *restrict program_);
static list$seats$Use_ seats$read_uses_(str *restrict text_);
static list$seats$Seat_ seats$read_seats_(str *restrict data_, rt_error *raised);
static void seats$sit_(str *restrict data_, str *restrict name_, str *restrict folder_, str *restrict note_, rt_error *raised);
static void seats$leave_(str *restrict data_, str *restrict name_, rt_error *raised);
static str seats$seat_text_(seats$Seat_ *restrict seat_, str *restrict home_);
static list$tuple2$str$i64 seats$programs_(list$seats$Use_ *restrict uses_);
static void seats$show_who_(str *restrict data_, str *restrict home_, list$seats$Use_ *restrict uses_, rt_error *raised);
static int tuple2$tuple2$str$str$i64$cmp(tuple2$tuple2$str$str$i64 a, tuple2$tuple2$str$str$i64 b);
static bool seats$show_check_(str *restrict data_, str *restrict home_, str *restrict path_, bool changed_, list$seats$Use_ *restrict uses_, rt_error *raised);
static void seats$test_uses_(rt_error *raised);
static bool seats$Use_$eq(seats$Use_ a, seats$Use_ b);
static bool list$tuple2$str$i64$eq(list$tuple2$str$i64 a, list$tuple2$str$i64 b);
static bool tuple2$str$i64$eq(tuple2$str$i64 a, tuple2$str$i64 b);
static int64_t def$run_(list$str *restrict args_, rt_error *raised);
static void def$main_(list$str *restrict args_);
static uint64_t tuple2$str$i64$hash(tuple2$str$i64 a);
static void tuple2$str$i64$show(rt_text *out, tuple2$str$i64 a);
static uint64_t tuple2$str$str$hash(tuple2$str$str a);
static bool tuple2$str$str$eq(tuple2$str$str a, tuple2$str$str b);
static void tuple2$str$str$show(rt_text *out, tuple2$str$str a);
LIST(list$disk$File_, disk$File_, disk$File_$clone)
LIST(list$tuple3$str$i64$i64, tuple3$str$i64$i64, tuple3$str$i64$i64$clone)
LIST(list$tuple2$i64$str, tuple2$i64$str, tuple2$i64$str$clone)
LIST(list$tuple3$i64$i64$str, tuple3$i64$i64$str, tuple3$i64$i64$str$clone)
LIST(list$copies$Document_, copies$Document_, copies$Document_$clone)
LIST(list$i64, int64_t, rt_same)
LIST(list$list$i64, list$i64, list$i64$clone)
LIST(list$tuple2$str$str, tuple2$str$str, tuple2$str$str$clone)
LIST(list$seats$Use_, seats$Use_, seats$Use_$clone)
LIST(list$seats$Seat_, seats$Seat_, seats$Seat_$clone)
LIST(list$tuple2$str$i64, tuple2$str$i64, tuple2$str$i64$clone)
LIST(list$tuple2$tuple2$str$str$i64, tuple2$tuple2$str$str$i64, tuple2$tuple2$str$str$i64$clone)
DICT(dict$str$i64, str, int64_t, str$hash, str$eq, str$clone, str$drop, str$show)
DICT(dict$str$disk$Change_, str, disk$Change_, str$hash, str$eq, str$clone, str$drop, str$show)
DICT(dict$str$disk$Group_, str, disk$Group_, str$hash, str$eq, str$clone, str$drop, str$show)
DICT(dict$str$bool, str, bool, str$hash, str$eq, str$clone, str$drop, str$show)
DICT(dict$str$str, str, str, str$hash, str$eq, str$clone, str$drop, str$show)
DICT(dict$str$list$i64, str, list$i64, str$hash, str$eq, str$clone, str$drop, str$show)
DICT(dict$str$copies$Place_, str, copies$Place_, str$hash, str$eq, str$clone, str$drop, str$show)
DICT(dict$tuple2$str$i64$bool, tuple2$str$i64, bool, tuple2$str$i64$hash, tuple2$str$i64$eq, tuple2$str$i64$clone, tuple2$str$i64$drop, tuple2$str$i64$show)
DICT(dict$tuple2$str$str$i64, tuple2$str$str, int64_t, tuple2$str$str$hash, tuple2$str$str$eq, tuple2$str$str$clone, tuple2$str$str$drop, tuple2$str$str$show)
SORT(tuple3$str$i64$i64, tuple3$str$i64$i64$cmp)
SORT(str, str$cmp)
SORT(tuple3$i64$i64$str, tuple3$i64$i64$str$cmp)
SORT(tuple2$i64$str, tuple2$i64$str$cmp)
SORT(tuple2$str$str, tuple2$str$str$cmp)
SORT(tuple2$tuple2$str$str$i64, tuple2$tuple2$str$str$i64$cmp)
static void list$str$drop(list$str *v) { for (int64_t i = 0; i < v->len; i++) str$drop(&v->data[i]); free(v->data); *v = (list$str){0}; }
static list$str list$str$clone(const list$str *v) { list$str r = list$str$new(v->len); for (int64_t i = 0; i < v->len; i++) r.data[i] = str$clone(&v->data[i]); return r; }
static list$str *list$str$set(list$str *p, list$str v) { list$str$drop(p); *p = v; return p; }
static list$str list$str$take(list$str *p) { list$str v = *p; *p = (list$str){0}; return v; }
static void ValueError_$drop(ValueError_ *v) { str$drop(&v->message_); }
static ValueError_ ValueError_$clone(const ValueError_ *v) { ValueError_ r = *v; r.message_ = str$clone(&v->message_); return r; }
static ValueError_ *ValueError_$set(ValueError_ *p, ValueError_ v) { ValueError_$drop(p); *p = v; return p; }
static ValueError_ ValueError_$take(ValueError_ *p) { ValueError_ v = *p; *p = (ValueError_){0}; return v; }
static void IoError_$drop(IoError_ *v) { str$drop(&v->message_); }
static IoError_ IoError_$clone(const IoError_ *v) { IoError_ r = *v; r.message_ = str$clone(&v->message_); return r; }
static IoError_ *IoError_$set(IoError_ *p, IoError_ v) { IoError_$drop(p); *p = v; return p; }
static IoError_ IoError_$take(IoError_ *p) { IoError_ v = *p; *p = (IoError_){0}; return v; }
static void disk$File_$drop(disk$File_ *v) { str$drop(&v->path_); }
static disk$File_ disk$File_$clone(const disk$File_ *v) { disk$File_ r = *v; r.path_ = str$clone(&v->path_); return r; }
static disk$File_ *disk$File_$set(disk$File_ *p, disk$File_ v) { disk$File_$drop(p); *p = v; return p; }
static disk$File_ disk$File_$take(disk$File_ *p) { disk$File_ v = *p; *p = (disk$File_){0}; return v; }
static void copies$Document_$drop(copies$Document_ *v) { str$drop(&v->path_); str$drop(&v->place_); }
static copies$Document_ copies$Document_$clone(const copies$Document_ *v) { copies$Document_ r = *v; r.path_ = str$clone(&v->path_); r.place_ = str$clone(&v->place_); return r; }
static copies$Document_ *copies$Document_$set(copies$Document_ *p, copies$Document_ v) { copies$Document_$drop(p); *p = v; return p; }
static copies$Document_ copies$Document_$take(copies$Document_ *p) { copies$Document_ v = *p; *p = (copies$Document_){0}; return v; }
static void copies$Place_$drop(copies$Place_ *v) { dict$str$i64$drop(&v->others_); }
static copies$Place_ copies$Place_$clone(const copies$Place_ *v) { copies$Place_ r = *v; r.others_ = dict$str$i64$clone(&v->others_); return r; }
static copies$Place_ *copies$Place_$set(copies$Place_ *p, copies$Place_ v) { copies$Place_$drop(p); *p = v; return p; }
static copies$Place_ copies$Place_$take(copies$Place_ *p) { copies$Place_ v = *p; *p = (copies$Place_){0}; return v; }
static void dict$str$i64$drop(dict$str$i64 *v) { for (int64_t i = dict$str$i64$next(v, 0); i < v->used; i = dict$str$i64$next(v, i + 1)) { str$drop(&v->entries[i].key); rt_keep(&v->entries[i].value); } free(v->entries); free(v->index); *v = (dict$str$i64){0}; }
static dict$str$i64 dict$str$i64$clone(const dict$str$i64 *v) { dict$str$i64 r = {0}; for (int64_t i = dict$str$i64$next(v, 0); i < v->used; i = dict$str$i64$next(v, i + 1)) { int64_t *p = dict$str$i64$put(&r, v->entries[i].key); *p = rt_same(&v->entries[i].value); } return r; }
static dict$str$i64 *dict$str$i64$set(dict$str$i64 *p, dict$str$i64 v) { dict$str$i64$drop(p); *p = v; return p; }
static dict$str$i64 dict$str$i64$take(dict$str$i64 *p) { dict$str$i64 v = *p; *p = (dict$str$i64){0}; return v; }
static void seats$Use_$drop(seats$Use_ *v) { str$drop(&v->program_); str$drop(&v->kind_); str$drop(&v->path_); }
static seats$Use_ seats$Use_$clone(const seats$Use_ *v) { seats$Use_ r = *v; r.program_ = str$clone(&v->program_); r.kind_ = str$clone(&v->kind_); r.path_ = str$clone(&v->path_); return r; }
static seats$Use_ *seats$Use_$set(seats$Use_ *p, seats$Use_ v) { seats$Use_$drop(p); *p = v; return p; }
static seats$Use_ seats$Use_$take(seats$Use_ *p) { seats$Use_ v = *p; *p = (seats$Use_){0}; return v; }
static void seats$Seat_$drop(seats$Seat_ *v) { str$drop(&v->name_); str$drop(&v->folder_); str$drop(&v->note_); }
static seats$Seat_ seats$Seat_$clone(const seats$Seat_ *v) { seats$Seat_ r = *v; r.name_ = str$clone(&v->name_); r.folder_ = str$clone(&v->folder_); r.note_ = str$clone(&v->note_); return r; }
static seats$Seat_ *seats$Seat_$set(seats$Seat_ *p, seats$Seat_ v) { seats$Seat_$drop(p); *p = v; return p; }
static seats$Seat_ seats$Seat_$take(seats$Seat_ *p) { seats$Seat_ v = *p; *p = (seats$Seat_){0}; return v; }
static void list$disk$File_$drop(list$disk$File_ *v) { for (int64_t i = 0; i < v->len; i++) disk$File_$drop(&v->data[i]); free(v->data); *v = (list$disk$File_){0}; }
static list$disk$File_ list$disk$File_$clone(const list$disk$File_ *v) { list$disk$File_ r = list$disk$File_$new(v->len); for (int64_t i = 0; i < v->len; i++) r.data[i] = disk$File_$clone(&v->data[i]); return r; }
static list$disk$File_ *list$disk$File_$set(list$disk$File_ *p, list$disk$File_ v) { list$disk$File_$drop(p); *p = v; return p; }
static list$disk$File_ list$disk$File_$take(list$disk$File_ *p) { list$disk$File_ v = *p; *p = (list$disk$File_){0}; return v; }
static void list$tuple3$str$i64$i64$drop(list$tuple3$str$i64$i64 *v) { for (int64_t i = 0; i < v->len; i++) tuple3$str$i64$i64$drop(&v->data[i]); free(v->data); *v = (list$tuple3$str$i64$i64){0}; }
static list$tuple3$str$i64$i64 list$tuple3$str$i64$i64$clone(const list$tuple3$str$i64$i64 *v) { list$tuple3$str$i64$i64 r = list$tuple3$str$i64$i64$new(v->len); for (int64_t i = 0; i < v->len; i++) r.data[i] = tuple3$str$i64$i64$clone(&v->data[i]); return r; }
static list$tuple3$str$i64$i64 *list$tuple3$str$i64$i64$set(list$tuple3$str$i64$i64 *p, list$tuple3$str$i64$i64 v) { list$tuple3$str$i64$i64$drop(p); *p = v; return p; }
static list$tuple3$str$i64$i64 list$tuple3$str$i64$i64$take(list$tuple3$str$i64$i64 *p) { list$tuple3$str$i64$i64 v = *p; *p = (list$tuple3$str$i64$i64){0}; return v; }
static void tuple3$str$i64$i64$drop(tuple3$str$i64$i64 *v) { str$drop(&v->f0_); }
static tuple3$str$i64$i64 tuple3$str$i64$i64$clone(const tuple3$str$i64$i64 *v) { tuple3$str$i64$i64 r = *v; r.f0_ = str$clone(&v->f0_); return r; }
static tuple3$str$i64$i64 *tuple3$str$i64$i64$set(tuple3$str$i64$i64 *p, tuple3$str$i64$i64 v) { tuple3$str$i64$i64$drop(p); *p = v; return p; }
static tuple3$str$i64$i64 tuple3$str$i64$i64$take(tuple3$str$i64$i64 *p) { tuple3$str$i64$i64 v = *p; *p = (tuple3$str$i64$i64){0}; return v; }
static void dict$str$disk$Change_$drop(dict$str$disk$Change_ *v) { for (int64_t i = dict$str$disk$Change_$next(v, 0); i < v->used; i = dict$str$disk$Change_$next(v, i + 1)) { str$drop(&v->entries[i].key); rt_keep(&v->entries[i].value); } free(v->entries); free(v->index); *v = (dict$str$disk$Change_){0}; }
static dict$str$disk$Change_ dict$str$disk$Change_$clone(const dict$str$disk$Change_ *v) { dict$str$disk$Change_ r = {0}; for (int64_t i = dict$str$disk$Change_$next(v, 0); i < v->used; i = dict$str$disk$Change_$next(v, i + 1)) { disk$Change_ *p = dict$str$disk$Change_$put(&r, v->entries[i].key); *p = rt_same(&v->entries[i].value); } return r; }
static dict$str$disk$Change_ *dict$str$disk$Change_$set(dict$str$disk$Change_ *p, dict$str$disk$Change_ v) { dict$str$disk$Change_$drop(p); *p = v; return p; }
static dict$str$disk$Change_ dict$str$disk$Change_$take(dict$str$disk$Change_ *p) { dict$str$disk$Change_ v = *p; *p = (dict$str$disk$Change_){0}; return v; }
static void tuple2$dict$str$disk$Change_$i64$drop(tuple2$dict$str$disk$Change_$i64 *v) { dict$str$disk$Change_$drop(&v->f0_); }
static tuple2$dict$str$disk$Change_$i64 tuple2$dict$str$disk$Change_$i64$clone(const tuple2$dict$str$disk$Change_$i64 *v) { tuple2$dict$str$disk$Change_$i64 r = *v; r.f0_ = dict$str$disk$Change_$clone(&v->f0_); return r; }
static tuple2$dict$str$disk$Change_$i64 *tuple2$dict$str$disk$Change_$i64$set(tuple2$dict$str$disk$Change_$i64 *p, tuple2$dict$str$disk$Change_$i64 v) { tuple2$dict$str$disk$Change_$i64$drop(p); *p = v; return p; }
static tuple2$dict$str$disk$Change_$i64 tuple2$dict$str$disk$Change_$i64$take(tuple2$dict$str$disk$Change_$i64 *p) { tuple2$dict$str$disk$Change_$i64 v = *p; *p = (tuple2$dict$str$disk$Change_$i64){0}; return v; }
static void dict$str$disk$Group_$drop(dict$str$disk$Group_ *v) { for (int64_t i = dict$str$disk$Group_$next(v, 0); i < v->used; i = dict$str$disk$Group_$next(v, i + 1)) { str$drop(&v->entries[i].key); rt_keep(&v->entries[i].value); } free(v->entries); free(v->index); *v = (dict$str$disk$Group_){0}; }
static dict$str$disk$Group_ dict$str$disk$Group_$clone(const dict$str$disk$Group_ *v) { dict$str$disk$Group_ r = {0}; for (int64_t i = dict$str$disk$Group_$next(v, 0); i < v->used; i = dict$str$disk$Group_$next(v, i + 1)) { disk$Group_ *p = dict$str$disk$Group_$put(&r, v->entries[i].key); *p = rt_same(&v->entries[i].value); } return r; }
static dict$str$disk$Group_ *dict$str$disk$Group_$set(dict$str$disk$Group_ *p, dict$str$disk$Group_ v) { dict$str$disk$Group_$drop(p); *p = v; return p; }
static dict$str$disk$Group_ dict$str$disk$Group_$take(dict$str$disk$Group_ *p) { dict$str$disk$Group_ v = *p; *p = (dict$str$disk$Group_){0}; return v; }
static void tuple2$i64$str$drop(tuple2$i64$str *v) { str$drop(&v->f1_); }
static tuple2$i64$str tuple2$i64$str$clone(const tuple2$i64$str *v) { tuple2$i64$str r = *v; r.f1_ = str$clone(&v->f1_); return r; }
static tuple2$i64$str *tuple2$i64$str$set(tuple2$i64$str *p, tuple2$i64$str v) { tuple2$i64$str$drop(p); *p = v; return p; }
static tuple2$i64$str tuple2$i64$str$take(tuple2$i64$str *p) { tuple2$i64$str v = *p; *p = (tuple2$i64$str){0}; return v; }
static void list$tuple2$i64$str$drop(list$tuple2$i64$str *v) { for (int64_t i = 0; i < v->len; i++) tuple2$i64$str$drop(&v->data[i]); free(v->data); *v = (list$tuple2$i64$str){0}; }
static list$tuple2$i64$str list$tuple2$i64$str$clone(const list$tuple2$i64$str *v) { list$tuple2$i64$str r = list$tuple2$i64$str$new(v->len); for (int64_t i = 0; i < v->len; i++) r.data[i] = tuple2$i64$str$clone(&v->data[i]); return r; }
static list$tuple2$i64$str *list$tuple2$i64$str$set(list$tuple2$i64$str *p, list$tuple2$i64$str v) { list$tuple2$i64$str$drop(p); *p = v; return p; }
static list$tuple2$i64$str list$tuple2$i64$str$take(list$tuple2$i64$str *p) { list$tuple2$i64$str v = *p; *p = (list$tuple2$i64$str){0}; return v; }
static void tuple3$i64$i64$str$drop(tuple3$i64$i64$str *v) { str$drop(&v->f2_); }
static tuple3$i64$i64$str tuple3$i64$i64$str$clone(const tuple3$i64$i64$str *v) { tuple3$i64$i64$str r = *v; r.f2_ = str$clone(&v->f2_); return r; }
static tuple3$i64$i64$str *tuple3$i64$i64$str$set(tuple3$i64$i64$str *p, tuple3$i64$i64$str v) { tuple3$i64$i64$str$drop(p); *p = v; return p; }
static tuple3$i64$i64$str tuple3$i64$i64$str$take(tuple3$i64$i64$str *p) { tuple3$i64$i64$str v = *p; *p = (tuple3$i64$i64$str){0}; return v; }
static void list$tuple3$i64$i64$str$drop(list$tuple3$i64$i64$str *v) { for (int64_t i = 0; i < v->len; i++) tuple3$i64$i64$str$drop(&v->data[i]); free(v->data); *v = (list$tuple3$i64$i64$str){0}; }
static list$tuple3$i64$i64$str list$tuple3$i64$i64$str$clone(const list$tuple3$i64$i64$str *v) { list$tuple3$i64$i64$str r = list$tuple3$i64$i64$str$new(v->len); for (int64_t i = 0; i < v->len; i++) r.data[i] = tuple3$i64$i64$str$clone(&v->data[i]); return r; }
static list$tuple3$i64$i64$str *list$tuple3$i64$i64$str$set(list$tuple3$i64$i64$str *p, list$tuple3$i64$i64$str v) { list$tuple3$i64$i64$str$drop(p); *p = v; return p; }
static list$tuple3$i64$i64$str list$tuple3$i64$i64$str$take(list$tuple3$i64$i64$str *p) { list$tuple3$i64$i64$str v = *p; *p = (list$tuple3$i64$i64$str){0}; return v; }
static void dict$str$bool$drop(dict$str$bool *v) { for (int64_t i = dict$str$bool$next(v, 0); i < v->used; i = dict$str$bool$next(v, i + 1)) { str$drop(&v->entries[i].key); rt_keep(&v->entries[i].value); } free(v->entries); free(v->index); *v = (dict$str$bool){0}; }
static dict$str$bool dict$str$bool$clone(const dict$str$bool *v) { dict$str$bool r = {0}; for (int64_t i = dict$str$bool$next(v, 0); i < v->used; i = dict$str$bool$next(v, i + 1)) { bool *p = dict$str$bool$put(&r, v->entries[i].key); *p = rt_same(&v->entries[i].value); } return r; }
static dict$str$bool *dict$str$bool$set(dict$str$bool *p, dict$str$bool v) { dict$str$bool$drop(p); *p = v; return p; }
static dict$str$bool dict$str$bool$take(dict$str$bool *p) { dict$str$bool v = *p; *p = (dict$str$bool){0}; return v; }
static void dict$str$str$drop(dict$str$str *v) { for (int64_t i = dict$str$str$next(v, 0); i < v->used; i = dict$str$str$next(v, i + 1)) { str$drop(&v->entries[i].key); str$drop(&v->entries[i].value); } free(v->entries); free(v->index); *v = (dict$str$str){0}; }
static dict$str$str dict$str$str$clone(const dict$str$str *v) { dict$str$str r = {0}; for (int64_t i = dict$str$str$next(v, 0); i < v->used; i = dict$str$str$next(v, i + 1)) { str *p = dict$str$str$put(&r, v->entries[i].key); *p = str$clone(&v->entries[i].value); } return r; }
static dict$str$str *dict$str$str$set(dict$str$str *p, dict$str$str v) { dict$str$str$drop(p); *p = v; return p; }
static dict$str$str dict$str$str$take(dict$str$str *p) { dict$str$str v = *p; *p = (dict$str$str){0}; return v; }
static void list$copies$Document_$drop(list$copies$Document_ *v) { for (int64_t i = 0; i < v->len; i++) copies$Document_$drop(&v->data[i]); free(v->data); *v = (list$copies$Document_){0}; }
static list$copies$Document_ list$copies$Document_$clone(const list$copies$Document_ *v) { list$copies$Document_ r = list$copies$Document_$new(v->len); for (int64_t i = 0; i < v->len; i++) r.data[i] = copies$Document_$clone(&v->data[i]); return r; }
static list$copies$Document_ *list$copies$Document_$set(list$copies$Document_ *p, list$copies$Document_ v) { list$copies$Document_$drop(p); *p = v; return p; }
static list$copies$Document_ list$copies$Document_$take(list$copies$Document_ *p) { list$copies$Document_ v = *p; *p = (list$copies$Document_){0}; return v; }
static void list$i64$drop(list$i64 *v) { free(v->data); *v = (list$i64){0}; }
static list$i64 list$i64$clone(const list$i64 *v) { return list$i64$from(v->data, v->len); }
static list$i64 *list$i64$set(list$i64 *p, list$i64 v) { list$i64$drop(p); *p = v; return p; }
static list$i64 list$i64$take(list$i64 *p) { list$i64 v = *p; *p = (list$i64){0}; return v; }
static void list$list$i64$drop(list$list$i64 *v) { for (int64_t i = 0; i < v->len; i++) list$i64$drop(&v->data[i]); free(v->data); *v = (list$list$i64){0}; }
static list$list$i64 list$list$i64$clone(const list$list$i64 *v) { list$list$i64 r = list$list$i64$new(v->len); for (int64_t i = 0; i < v->len; i++) r.data[i] = list$i64$clone(&v->data[i]); return r; }
static list$list$i64 *list$list$i64$set(list$list$i64 *p, list$list$i64 v) { list$list$i64$drop(p); *p = v; return p; }
static list$list$i64 list$list$i64$take(list$list$i64 *p) { list$list$i64 v = *p; *p = (list$list$i64){0}; return v; }
static void tuple2$list$list$i64$i64$drop(tuple2$list$list$i64$i64 *v) { list$list$i64$drop(&v->f0_); }
static tuple2$list$list$i64$i64 tuple2$list$list$i64$i64$clone(const tuple2$list$list$i64$i64 *v) { tuple2$list$list$i64$i64 r = *v; r.f0_ = list$list$i64$clone(&v->f0_); return r; }
static tuple2$list$list$i64$i64 *tuple2$list$list$i64$i64$set(tuple2$list$list$i64$i64 *p, tuple2$list$list$i64$i64 v) { tuple2$list$list$i64$i64$drop(p); *p = v; return p; }
static tuple2$list$list$i64$i64 tuple2$list$list$i64$i64$take(tuple2$list$list$i64$i64 *p) { tuple2$list$list$i64$i64 v = *p; *p = (tuple2$list$list$i64$i64){0}; return v; }
static void dict$str$list$i64$drop(dict$str$list$i64 *v) { for (int64_t i = dict$str$list$i64$next(v, 0); i < v->used; i = dict$str$list$i64$next(v, i + 1)) { str$drop(&v->entries[i].key); list$i64$drop(&v->entries[i].value); } free(v->entries); free(v->index); *v = (dict$str$list$i64){0}; }
static dict$str$list$i64 dict$str$list$i64$clone(const dict$str$list$i64 *v) { dict$str$list$i64 r = {0}; for (int64_t i = dict$str$list$i64$next(v, 0); i < v->used; i = dict$str$list$i64$next(v, i + 1)) { list$i64 *p = dict$str$list$i64$put(&r, v->entries[i].key); *p = list$i64$clone(&v->entries[i].value); } return r; }
static dict$str$list$i64 *dict$str$list$i64$set(dict$str$list$i64 *p, dict$str$list$i64 v) { dict$str$list$i64$drop(p); *p = v; return p; }
static dict$str$list$i64 dict$str$list$i64$take(dict$str$list$i64 *p) { dict$str$list$i64 v = *p; *p = (dict$str$list$i64){0}; return v; }
static void dict$str$copies$Place_$drop(dict$str$copies$Place_ *v) { for (int64_t i = dict$str$copies$Place_$next(v, 0); i < v->used; i = dict$str$copies$Place_$next(v, i + 1)) { str$drop(&v->entries[i].key); copies$Place_$drop(&v->entries[i].value); } free(v->entries); free(v->index); *v = (dict$str$copies$Place_){0}; }
static dict$str$copies$Place_ dict$str$copies$Place_$clone(const dict$str$copies$Place_ *v) { dict$str$copies$Place_ r = {0}; for (int64_t i = dict$str$copies$Place_$next(v, 0); i < v->used; i = dict$str$copies$Place_$next(v, i + 1)) { copies$Place_ *p = dict$str$copies$Place_$put(&r, v->entries[i].key); *p = copies$Place_$clone(&v->entries[i].value); } return r; }
static dict$str$copies$Place_ *dict$str$copies$Place_$set(dict$str$copies$Place_ *p, dict$str$copies$Place_ v) { dict$str$copies$Place_$drop(p); *p = v; return p; }
static dict$str$copies$Place_ dict$str$copies$Place_$take(dict$str$copies$Place_ *p) { dict$str$copies$Place_ v = *p; *p = (dict$str$copies$Place_){0}; return v; }
static void tuple2$str$str$drop(tuple2$str$str *v) { str$drop(&v->f0_); str$drop(&v->f1_); }
static tuple2$str$str tuple2$str$str$clone(const tuple2$str$str *v) { tuple2$str$str r = *v; r.f0_ = str$clone(&v->f0_); r.f1_ = str$clone(&v->f1_); return r; }
static tuple2$str$str *tuple2$str$str$set(tuple2$str$str *p, tuple2$str$str v) { tuple2$str$str$drop(p); *p = v; return p; }
static tuple2$str$str tuple2$str$str$take(tuple2$str$str *p) { tuple2$str$str v = *p; *p = (tuple2$str$str){0}; return v; }
static void list$tuple2$str$str$drop(list$tuple2$str$str *v) { for (int64_t i = 0; i < v->len; i++) tuple2$str$str$drop(&v->data[i]); free(v->data); *v = (list$tuple2$str$str){0}; }
static list$tuple2$str$str list$tuple2$str$str$clone(const list$tuple2$str$str *v) { list$tuple2$str$str r = list$tuple2$str$str$new(v->len); for (int64_t i = 0; i < v->len; i++) r.data[i] = tuple2$str$str$clone(&v->data[i]); return r; }
static list$tuple2$str$str *list$tuple2$str$str$set(list$tuple2$str$str *p, list$tuple2$str$str v) { list$tuple2$str$str$drop(p); *p = v; return p; }
static list$tuple2$str$str list$tuple2$str$str$take(list$tuple2$str$str *p) { list$tuple2$str$str v = *p; *p = (list$tuple2$str$str){0}; return v; }
static void option$str$drop(option$str *v) { if (v->some) str$drop(&v->v); v->some = false; }
static option$str option$str$clone(const option$str *v) { option$str r = *v; if (v->some) r.v = str$clone(&v->v); return r; }
static option$str *option$str$set(option$str *p, option$str v) { option$str$drop(p); *p = v; return p; }
static option$str option$str$take(option$str *p) { option$str v = *p; *p = (option$str){0}; return v; }
static void list$seats$Use_$drop(list$seats$Use_ *v) { for (int64_t i = 0; i < v->len; i++) seats$Use_$drop(&v->data[i]); free(v->data); *v = (list$seats$Use_){0}; }
static list$seats$Use_ list$seats$Use_$clone(const list$seats$Use_ *v) { list$seats$Use_ r = list$seats$Use_$new(v->len); for (int64_t i = 0; i < v->len; i++) r.data[i] = seats$Use_$clone(&v->data[i]); return r; }
static list$seats$Use_ *list$seats$Use_$set(list$seats$Use_ *p, list$seats$Use_ v) { list$seats$Use_$drop(p); *p = v; return p; }
static list$seats$Use_ list$seats$Use_$take(list$seats$Use_ *p) { list$seats$Use_ v = *p; *p = (list$seats$Use_){0}; return v; }
static void list$seats$Seat_$drop(list$seats$Seat_ *v) { for (int64_t i = 0; i < v->len; i++) seats$Seat_$drop(&v->data[i]); free(v->data); *v = (list$seats$Seat_){0}; }
static list$seats$Seat_ list$seats$Seat_$clone(const list$seats$Seat_ *v) { list$seats$Seat_ r = list$seats$Seat_$new(v->len); for (int64_t i = 0; i < v->len; i++) r.data[i] = seats$Seat_$clone(&v->data[i]); return r; }
static list$seats$Seat_ *list$seats$Seat_$set(list$seats$Seat_ *p, list$seats$Seat_ v) { list$seats$Seat_$drop(p); *p = v; return p; }
static list$seats$Seat_ list$seats$Seat_$take(list$seats$Seat_ *p) { list$seats$Seat_ v = *p; *p = (list$seats$Seat_){0}; return v; }
static void tuple2$str$i64$drop(tuple2$str$i64 *v) { str$drop(&v->f0_); }
static tuple2$str$i64 tuple2$str$i64$clone(const tuple2$str$i64 *v) { tuple2$str$i64 r = *v; r.f0_ = str$clone(&v->f0_); return r; }
static tuple2$str$i64 *tuple2$str$i64$set(tuple2$str$i64 *p, tuple2$str$i64 v) { tuple2$str$i64$drop(p); *p = v; return p; }
static tuple2$str$i64 tuple2$str$i64$take(tuple2$str$i64 *p) { tuple2$str$i64 v = *p; *p = (tuple2$str$i64){0}; return v; }
static void list$tuple2$str$i64$drop(list$tuple2$str$i64 *v) { for (int64_t i = 0; i < v->len; i++) tuple2$str$i64$drop(&v->data[i]); free(v->data); *v = (list$tuple2$str$i64){0}; }
static list$tuple2$str$i64 list$tuple2$str$i64$clone(const list$tuple2$str$i64 *v) { list$tuple2$str$i64 r = list$tuple2$str$i64$new(v->len); for (int64_t i = 0; i < v->len; i++) r.data[i] = tuple2$str$i64$clone(&v->data[i]); return r; }
static list$tuple2$str$i64 *list$tuple2$str$i64$set(list$tuple2$str$i64 *p, list$tuple2$str$i64 v) { list$tuple2$str$i64$drop(p); *p = v; return p; }
static list$tuple2$str$i64 list$tuple2$str$i64$take(list$tuple2$str$i64 *p) { list$tuple2$str$i64 v = *p; *p = (list$tuple2$str$i64){0}; return v; }
static void dict$tuple2$str$i64$bool$drop(dict$tuple2$str$i64$bool *v) { for (int64_t i = dict$tuple2$str$i64$bool$next(v, 0); i < v->used; i = dict$tuple2$str$i64$bool$next(v, i + 1)) { tuple2$str$i64$drop(&v->entries[i].key); rt_keep(&v->entries[i].value); } free(v->entries); free(v->index); *v = (dict$tuple2$str$i64$bool){0}; }
static dict$tuple2$str$i64$bool dict$tuple2$str$i64$bool$clone(const dict$tuple2$str$i64$bool *v) { dict$tuple2$str$i64$bool r = {0}; for (int64_t i = dict$tuple2$str$i64$bool$next(v, 0); i < v->used; i = dict$tuple2$str$i64$bool$next(v, i + 1)) { bool *p = dict$tuple2$str$i64$bool$put(&r, v->entries[i].key); *p = rt_same(&v->entries[i].value); } return r; }
static dict$tuple2$str$i64$bool *dict$tuple2$str$i64$bool$set(dict$tuple2$str$i64$bool *p, dict$tuple2$str$i64$bool v) { dict$tuple2$str$i64$bool$drop(p); *p = v; return p; }
static dict$tuple2$str$i64$bool dict$tuple2$str$i64$bool$take(dict$tuple2$str$i64$bool *p) { dict$tuple2$str$i64$bool v = *p; *p = (dict$tuple2$str$i64$bool){0}; return v; }
static void dict$tuple2$str$str$i64$drop(dict$tuple2$str$str$i64 *v) { for (int64_t i = dict$tuple2$str$str$i64$next(v, 0); i < v->used; i = dict$tuple2$str$str$i64$next(v, i + 1)) { tuple2$str$str$drop(&v->entries[i].key); rt_keep(&v->entries[i].value); } free(v->entries); free(v->index); *v = (dict$tuple2$str$str$i64){0}; }
static dict$tuple2$str$str$i64 dict$tuple2$str$str$i64$clone(const dict$tuple2$str$str$i64 *v) { dict$tuple2$str$str$i64 r = {0}; for (int64_t i = dict$tuple2$str$str$i64$next(v, 0); i < v->used; i = dict$tuple2$str$str$i64$next(v, i + 1)) { int64_t *p = dict$tuple2$str$str$i64$put(&r, v->entries[i].key); *p = rt_same(&v->entries[i].value); } return r; }
static dict$tuple2$str$str$i64 *dict$tuple2$str$str$i64$set(dict$tuple2$str$str$i64 *p, dict$tuple2$str$str$i64 v) { dict$tuple2$str$str$i64$drop(p); *p = v; return p; }
static dict$tuple2$str$str$i64 dict$tuple2$str$str$i64$take(dict$tuple2$str$str$i64 *p) { dict$tuple2$str$str$i64 v = *p; *p = (dict$tuple2$str$str$i64){0}; return v; }
static void tuple2$tuple2$str$str$i64$drop(tuple2$tuple2$str$str$i64 *v) { tuple2$str$str$drop(&v->f0_); }
static tuple2$tuple2$str$str$i64 tuple2$tuple2$str$str$i64$clone(const tuple2$tuple2$str$str$i64 *v) { tuple2$tuple2$str$str$i64 r = *v; r.f0_ = tuple2$str$str$clone(&v->f0_); return r; }
static tuple2$tuple2$str$str$i64 *tuple2$tuple2$str$str$i64$set(tuple2$tuple2$str$str$i64 *p, tuple2$tuple2$str$str$i64 v) { tuple2$tuple2$str$str$i64$drop(p); *p = v; return p; }
static tuple2$tuple2$str$str$i64 tuple2$tuple2$str$str$i64$take(tuple2$tuple2$str$str$i64 *p) { tuple2$tuple2$str$str$i64 v = *p; *p = (tuple2$tuple2$str$str$i64){0}; return v; }
static void list$tuple2$tuple2$str$str$i64$drop(list$tuple2$tuple2$str$str$i64 *v) { for (int64_t i = 0; i < v->len; i++) tuple2$tuple2$str$str$i64$drop(&v->data[i]); free(v->data); *v = (list$tuple2$tuple2$str$str$i64){0}; }
static list$tuple2$tuple2$str$str$i64 list$tuple2$tuple2$str$str$i64$clone(const list$tuple2$tuple2$str$str$i64 *v) { list$tuple2$tuple2$str$str$i64 r = list$tuple2$tuple2$str$str$i64$new(v->len); for (int64_t i = 0; i < v->len; i++) r.data[i] = tuple2$tuple2$str$str$i64$clone(&v->data[i]); return r; }
static list$tuple2$tuple2$str$str$i64 *list$tuple2$tuple2$str$str$i64$set(list$tuple2$tuple2$str$str$i64 *p, list$tuple2$tuple2$str$str$i64 v) { list$tuple2$tuple2$str$str$i64$drop(p); *p = v; return p; }
static list$tuple2$tuple2$str$str$i64 list$tuple2$tuple2$str$str$i64$take(list$tuple2$tuple2$str$str$i64 *p) { list$tuple2$tuple2$str$str$i64 v = *p; *p = (list$tuple2$tuple2$str$str$i64){0}; return v; }
static void ValueError_$show(rt_text *out, ValueError_ a) { rt_put(out, a.message_); }
static void IoError_$show(rt_text *out, IoError_ a) { rt_put(out, a.message_); }
static int64_t disk$now_(void) {
    rt_error err = {0};
    int64_t ret = {0};
    ret = rt_to_i64(rt_time(), 2000020);
    goto done;
done:;
    return ret;
}
static int tuple3$str$i64$i64$cmp(tuple3$str$i64$i64 a, tuple3$str$i64$i64 b) { int c; c = str$cmp(a.f0_, b.f0_); if (c) return c; c = int64_t$cmp(a.f1_, b.f1_); if (c) return c; c = int64_t$cmp(a.f2_, b.f2_); if (c) return c; return 0; }
static list$disk$File_ disk$scan_(str *restrict folder_, rt_error *raised) {
    rt_error err = {0};
    list$tuple3$str$i64$i64 t2 = {0};
    list$tuple3$str$i64$i64 t3 = {0};
    list$str t4 = {0};
    list$disk$File_ t5 = {0};
    list$disk$File_ ret = {0};
    ret = ({ list$disk$File_$drop(&t5);     { list$tuple3$str$i64$i64 *l1 = &(*list$tuple3$str$i64$i64$set(&t3, ({ list$tuple3$str$i64$i64$set(&t2, ({ list$tuple3$str$i64$i64 r = ({ rt_finds found = rt_scan((*folder_), &err); list$tuple3$str$i64$i64 l = list$tuple3$str$i64$i64$new(found.len); for (int64_t i = 0; i < found.len; i++) l.data[i] = (tuple3$str$i64$i64){found.data[i].path, found.data[i].size, found.data[i].time}; free(found.data); l; }); if (UNLIKELY(err.kind)) goto failed; r; })); list$tuple3$str$i64$i64$arrange(&t2, tuple3$str$i64$i64$order(t2.data, t2.len)); list$tuple3$str$i64$i64$take(&t2); })));     int64_t b1 = 0, e1 = l1->len;     for (int64_t c1 = b1; c1 < e1; c1++) {     str *path_ = &l1->data[c1].f0_;     int64_t size_ = l1->data[c1].f1_;     int64_t when_ = l1->data[c1].f2_;     list$disk$File_$append(&t5, ((disk$File_){.path_ = (({ str x = s$0; rt_find((*path_), x) != NULL; }) ? rt_join(s$1, (*list$str$set(&t4, rt_split((*path_), s$0, -1, 2000024)))) : str$clone(&(*path_))), .size_ = size_, .time_ = when_}));     } } list$disk$File_$take(&t5); });
    goto done;
    goto done;
failed:; *raised = err;
done:;
    list$tuple3$str$i64$i64$drop(&t2);
    list$tuple3$str$i64$i64$drop(&t3);
    list$str$drop(&t4);
    list$disk$File_$drop(&t5);
    return ret;
}
static bool disk$inside_(str *restrict path_, str *restrict folder_) {
    rt_error err = {0};
    str t1 = {0};
    bool ret = {0};
    ret = ((str$eq((*path_), (*folder_))) || (str$eq((*folder_), s$2)) || ((rt_length((*path_)) > rt_length((*folder_))) && (str$eq((*str$set(&t1, str$at((*path_), rt_length((*folder_)), 2000027))), s$2)) && rt_startswith((*path_), (*folder_))));
    goto done;
done:;
    str$drop(&t1);
    return ret;
}
static str disk$state_name_(str *restrict data_, str *restrict folder_) {
    rt_error err = {0};
    str t1 = {0};
    list$str t2 = {0};
    str t3 = {0};
    str ret = {0};
    ret = rt_concat((*str$set(&t1, rt_concat((*data_), s$3))), (*str$set(&t3, rt_join(s$4, (*list$str$set(&t2, rt_split((*folder_), s$2, -1, 2000030)))))));
    goto done;
done:;
    str$drop(&t1);
    list$str$drop(&t2);
    str$drop(&t3);
    return ret;
}
static list$disk$File_ disk$load_(str *restrict name_, rt_error *raised) {
    rt_error err = {0};
    list$disk$File_ files_ = {0};
    str t3 = {0};
    list$str parts_ = {0};
    str t5 = {0};
    list$disk$File_ ret = {0};
    {
    list$disk$File_ v1_0 = ((list$disk$File_){0});
    list$disk$File_$set(&files_, v1_0);
    }
    { rt_cut l2 = rt_start((*str$set(&t3, ({ str r = rt_read_file((*name_), true, &err); if (UNLIKELY(err.kind)) goto failed; r; }))), RT_SPACE, -1, 2000034); str s2;
    for (int64_t i2 = 0; rt_next_line(&l2, &s2); i2++) {
    str *line_ = &s2;
    {
    list$str v4_0 = rt_split((*line_), s$1, INT64_C(2), 2000035);
    list$str$set(&parts_, v4_0);
    }
    (void)(list$disk$File_$append(&files_, ({ str$set(&t5, str$clone(&(*list$str$at(&parts_, INT64_C(2), 2000036)))); __auto_type x6 = ({ int64_t r = rt_read_whole((*list$str$at(&parts_, INT64_C(0), 2000036)), 10, 9223372036854775807u, 9223372036854775808u, "i64", &err); if (UNLIKELY(err.kind)) goto failed; r; }); __auto_type x7 = ({ int64_t r = rt_read_whole((*list$str$at(&parts_, INT64_C(1), 2000036)), 10, 9223372036854775807u, 9223372036854775808u, "i64", &err); if (UNLIKELY(err.kind)) goto failed; r; }); ((disk$File_){.path_ = str$take(&t5), .size_ = x6, .time_ = x7}); })));
    } }
    ret = list$disk$File_$take(&files_);
    goto done;
    goto done;
failed:; *raised = err;
done:;
    list$disk$File_$drop(&files_);
    str$drop(&t3);
    list$str$drop(&parts_);
    str$drop(&t5);
    return ret;
}
static void disk$save_(str *restrict name_, list$disk$File_ *restrict files_, rt_error *raised) {
    rt_error err = {0};
    list$str t5 = {0};
    list$str t6 = {0};
    str t7 = {0};
    (void)(({ rt_write_file((*name_), (*str$set(&t7, rt_join(s$0, (*list$str$set(&t6, ({ list$str$drop(&t5);     { list$disk$File_ *l1 = &(*files_);     int64_t b1 = 0, e1 = l1->len;     for (int64_t c1 = b1; c1 < e1; c1++) {     disk$File_ *f_ = &l1->data[c1];     list$str$append(&t5, ({     int64_t v2 = (*f_).size_;     int64_t v3 = (*f_).time_;     str *v4 = &(*f_).path_; rt_text o = {0}, *out = &o; int64_t$show(out, v2); rt_put(out, s$1); int64_t$show(out, v3); rt_put(out, s$1); rt_put(out, (*v4)); rt_finish(out); }));     } } list$str$take(&t5); })))))), &err); if (UNLIKELY(err.kind)) goto failed; }));
    goto done;
failed:; *raised = err;
done:;
    list$str$drop(&t5);
    list$str$drop(&t6);
    str$drop(&t7);
}
static list$disk$File_ disk$compare_(list$disk$File_ *restrict old_, list$disk$File_ new_, list$str *restrict diary_) {
    rt_error err = {0};
    list$str t3 = {0};
    list$str closed_ = {0};
    list$disk$File_ kept_ = {0};
    int64_t i_ = {0};
    int64_t before_ = {0};
    bool same_ = {0};
    list$disk$File_ t16 = {0};
    list$str t18 = {0};
    list$str t19 = {0};
    list$disk$File_ ret = {0};
    {
    list$str v1_0 = ({ list$str$drop(&t3);     { list$disk$File_ *l2 = &new_;     int64_t b2 = 0, e2 = l2->len;     for (int64_t c2 = b2; c2 < e2; c2++) {     disk$File_ *f_ = &l2->data[c2];     if (!(((*f_).size_ < INT64_C(0)))) continue;     list$str$append(&t3, str$clone(&(*f_).path_));     } } list$str$take(&t3); });
    list$str$set(&closed_, v1_0);
    }
    {
    list$disk$File_ v4_0 = ((list$disk$File_){0});
    list$disk$File_$set(&kept_, v4_0);
    }
    {
    int64_t v5_0 = INT64_C(0);
    i_ = v5_0;
    }
    { list$disk$File_ *l6 = &new_;
    int64_t b6 = 0, e6 = l6->len;
    for (int64_t c6 = b6; c6 < e6; c6++) {
    disk$File_ *f_ = &l6->data[c6];
    while (((i_ < (*old_).len) && (str$cmp((*list$disk$File_$at(&(*old_), i_, 2000048)).path_, (*f_).path_) == -1))) {
    (void)(disk$missing_(&(*list$disk$File_$at(&(*old_), i_, 2000049)), &closed_, &(*diary_), &kept_));
    { int64_t *p7 = &i_;
    *p7 = rt_add((*p7), INT64_C(1), 2000050); }
    }
    {
    int64_t v8_0 = (-INT64_C(1));
    before_ = v8_0;
    }
    if (((i_ < (*old_).len) && (str$eq((*list$disk$File_$at(&(*old_), i_, 2000052)).path_, (*f_).path_)))) {
    {
    int64_t v9_0 = (*list$disk$File_$at(&(*old_), i_, 2000053)).size_;
    before_ = v9_0;
    }
    {
    bool v10_0 = ((before_ == (*f_).size_) && ((*list$disk$File_$at(&(*old_), i_, 2000054)).time_ == (*f_).time_));
    same_ = v10_0;
    }
    { int64_t *p11 = &i_;
    *p11 = rt_add((*p11), INT64_C(1), 2000055); }
    if (same_) {
    continue;
    } else {
    }
    } else {
    }
    if (((*f_).size_ >= INT64_C(0))) {
    (void)(list$str$append(&(*diary_), ({     int64_t v12 = before_;     int64_t v13 = (*f_).size_;     str *v14 = &(*f_).path_; rt_text o = {0}, *out = &o; int64_t$show(out, v12); rt_put(out, s$1); int64_t$show(out, v13); rt_put(out, s$1); rt_put(out, (*v14)); rt_finish(out); })));
    } else {
    }
    } }
    while ((i_ < (*old_).len)) {
    (void)(disk$missing_(&(*list$disk$File_$at(&(*old_), i_, 2000061)), &closed_, &(*diary_), &kept_));
    { int64_t *p15 = &i_;
    *p15 = rt_add((*p15), INT64_C(1), 2000062); }
    }
    if ((kept_.len == INT64_C(0))) {
    ret = list$disk$File_$take(&new_);
    goto done;
    } else {
    }
    (void)(({ list$disk$File_ *l = &kept_; list$disk$File_ *m = &new_; list$disk$File_$extend(l, m->data, m->len); }));
    ret = ({ list$disk$File_$set(&t16, list$disk$File_$clone(&kept_)); list$str$set(&t19, ({ list$str$drop(&t18);     { list$disk$File_ *l17 = &t16;     int64_t b17 = 0, e17 = l17->len;     for (int64_t c17 = b17; c17 < e17; c17++) {     disk$File_ *f_ = &l17->data[c17];     list$str$append(&t18, str$clone(&(*f_).path_));     } } list$str$take(&t18); })); list$disk$File_$arrange(&t16, str$order(t19.data, t19.len)); list$disk$File_$take(&t16); });
    goto done;
done:;
    list$disk$File_$drop(&new_);
    list$str$drop(&t3);
    list$str$drop(&closed_);
    list$disk$File_$drop(&kept_);
    list$disk$File_$drop(&t16);
    list$str$drop(&t18);
    list$str$drop(&t19);
    return ret;
}
static void disk$missing_(disk$File_ *restrict f_, list$str *restrict closed_, list$str *restrict diary_, list$disk$File_ *restrict kept_) {
    rt_error err = {0};
    { list$str *l1 = &(*closed_);
    int64_t b1 = 0, e1 = l1->len;
    for (int64_t c1 = b1; c1 < e1; c1++) {
    str *folder_ = &l1->data[c1];
    if (disk$inside_(&(*f_).path_, &(*folder_))) {
    (void)(list$disk$File_$append(&(*kept_), disk$File_$clone(&(*f_))));
    goto done;
    } else {
    }
    } }
    if (((*f_).size_ >= INT64_C(0))) {
    (void)(list$str$append(&(*diary_), ({     int64_t v2 = (*f_).size_;     str *v3 = &(*f_).path_; rt_text o = {0}, *out = &o; int64_t$show(out, v2); rt_put(out, s$5); rt_put(out, (*v3)); rt_finish(out); })));
    } else {
    }
done:;
}
static bool list$str$has(list$str a, str b) { for (int64_t i = 0; i < a.len; i++) if (str$eq(a.data[i], b)) return true; return false; }
static void disk$look_(str *restrict data_, list$str *restrict folders_, rt_error *raised) {
    rt_error err = {0};
    str t3 = {0};
    list$disk$File_ t4 = {0};
    list$str t5 = {0};
    list$str known_ = {0};
    list$str diary_ = {0};
    list$disk$File_ files_ = {0};
    str name_ = {0};
    list$disk$File_ t11 = {0};
    int64_t when_ = {0};
    str t16 = {0};
    list$disk$File_ t17 = {0};
    list$str t19 = {0};
    str t22 = {0};
    str t23 = {0};
    {
    list$str v1_0 = ({ list$str$drop(&t5);     { list$disk$File_ *l2 = &(*list$disk$File_$set(&t4, ({ list$disk$File_ r = disk$scan_(&(*str$set(&t3, rt_concat((*data_), s$6))), &err); if (UNLIKELY(err.kind)) goto failed; r; })));     int64_t b2 = 0, e2 = l2->len;     for (int64_t c2 = b2; c2 < e2; c2++) {     disk$File_ *f_ = &l2->data[c2];     list$str$append(&t5, str$clone(&(*f_).path_));     } } list$str$take(&t5); });
    list$str$set(&known_, v1_0);
    }
    {
    list$str v6_0 = ((list$str){0});
    list$str$set(&diary_, v6_0);
    }
    { list$str *l7 = &(*folders_);
    int64_t b7 = 0, e7 = l7->len;
    for (int64_t c7 = b7; c7 < e7; c7++) {
    str *folder_ = &l7->data[c7];
    {
    list$disk$File_ v8_0 = ({ list$disk$File_ r = disk$scan_(&(*folder_), &err); if (UNLIKELY(err.kind)) goto failed; r; });
    list$disk$File_$set(&files_, v8_0);
    }
    {
    str v9_0 = disk$state_name_(&(*data_), &(*folder_));
    str$set(&name_, v9_0);
    }
    if (({ str x = name_; list$str$has(known_, x); })) {
    {
    list$disk$File_ v10_0 = disk$compare_(&(*list$disk$File_$set(&t11, ({ list$disk$File_ r = disk$load_(&name_, &err); if (UNLIKELY(err.kind)) goto failed; r; }))), list$disk$File_$take(&files_), &diary_);
    list$disk$File_$set(&files_, v10_0);
    }
    } else {
    {
    str *v12 = &(*folder_);
    int64_t v13 = files_.len;
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$7);
    rt_put(out, (*v12));
    rt_put(out, s$8);
    int64_t$show(out, v13);
    rt_put(out, s$9);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    }
    (void)(({ disk$save_(&name_, &files_, &err); if (UNLIKELY(err.kind)) goto failed; }));
    } }
    {
    int64_t v14_0 = disk$now_();
    when_ = v14_0;
    }
    { list$disk$File_ *l15 = &(*list$disk$File_$set(&t17, ({ list$disk$File_ r = disk$scan_(&(*str$set(&t16, rt_concat((*data_), s$10))), &err); if (UNLIKELY(err.kind)) goto failed; r; })));
    int64_t b15 = 0, e15 = l15->len;
    for (int64_t c15 = b15; c15 < e15; c15++) {
    disk$File_ *f_ = &l15->data[c15];
    {
    int64_t v18_0 = ({ int64_t a = when_; int64_t b = rt_add(({ int64_t r = rt_read_whole((*list$str$end(&(*list$str$set(&t19, rt_split((*f_).path_, s$2, -1, 2000090))), INT64_C(1), 2000090)), 10, 9223372036854775807u, 9223372036854775808u, "i64", &err); if (UNLIKELY(err.kind)) goto failed; r; }), INT64_C(1), 2000090); b > a ? b : a; });
    when_ = v18_0;
    }
    } }
    (void)(({ rt_write_file((*str$set(&t22, ({     str *v20 = &(*data_);     int64_t v21 = when_; rt_text o = {0}, *out = &o; rt_put(out, (*v20)); rt_put(out, s$11); int64_t$show(out, v21); rt_finish(out); }))), (*str$set(&t23, rt_join(s$0, diary_))), &err); if (UNLIKELY(err.kind)) goto failed; }));
    goto done;
failed:; *raised = err;
done:;
    str$drop(&t3);
    list$disk$File_$drop(&t4);
    list$str$drop(&t5);
    list$str$drop(&known_);
    list$str$drop(&diary_);
    list$disk$File_$drop(&files_);
    str$drop(&name_);
    list$disk$File_$drop(&t11);
    str$drop(&t16);
    list$disk$File_$drop(&t17);
    list$str$drop(&t19);
    str$drop(&t22);
    str$drop(&t23);
}
static tuple2$dict$str$disk$Change_$i64 disk$net_changes_(str *restrict data_, int64_t since_, rt_error *raised) {
    rt_error err = {0};
    dict$str$disk$Change_ net_ = {0};
    int64_t start_ = {0};
    str t4 = {0};
    list$disk$File_ t5 = {0};
    list$str t7 = {0};
    int64_t when_ = {0};
    str t10 = {0};
    list$str parts_ = {0};
    int64_t before_ = {0};
    int64_t after_ = {0};
    tuple2$dict$str$disk$Change_$i64 ret = {0};
    {
    dict$str$disk$Change_ v1_0 = ((dict$str$disk$Change_){0});
    dict$str$disk$Change_$set(&net_, v1_0);
    }
    {
    int64_t v2_0 = INT64_C(0);
    start_ = v2_0;
    }
    { list$disk$File_ *l3 = &(*list$disk$File_$set(&t5, ({ list$disk$File_ r = disk$scan_(&(*str$set(&t4, rt_concat((*data_), s$10))), &err); if (UNLIKELY(err.kind)) goto failed; r; })));
    int64_t b3 = 0, e3 = l3->len;
    for (int64_t c3 = b3; c3 < e3; c3++) {
    disk$File_ *f_ = &l3->data[c3];
    {
    int64_t v6_0 = ({ int64_t r = rt_read_whole((*list$str$end(&(*list$str$set(&t7, rt_split((*f_).path_, s$2, -1, 2000098))), INT64_C(1), 2000098)), 10, 9223372036854775807u, 9223372036854775808u, "i64", &err); if (UNLIKELY(err.kind)) goto failed; r; });
    when_ = v6_0;
    }
    if (((start_ == INT64_C(0)) || (when_ <= since_))) {
    {
    int64_t v8_0 = when_;
    start_ = v8_0;
    }
    continue;
    } else {
    }
    { rt_cut l9 = rt_start((*str$set(&t10, ({ str r = rt_read_file((*f_).path_, true, &err); if (UNLIKELY(err.kind)) goto failed; r; }))), RT_SPACE, -1, 2000102); str s9;
    for (int64_t i9 = 0; rt_next_line(&l9, &s9); i9++) {
    str *line_ = &s9;
    {
    list$str v11_0 = rt_split((*line_), s$1, INT64_C(2), 2000103);
    list$str$set(&parts_, v11_0);
    }
    {
    int64_t v12_0 = ({ int64_t r = rt_read_whole((*list$str$at(&parts_, INT64_C(0), 2000104)), 10, 9223372036854775807u, 9223372036854775808u, "i64", &err); if (UNLIKELY(err.kind)) goto failed; r; });
    int64_t v12_1 = ({ int64_t r = rt_read_whole((*list$str$at(&parts_, INT64_C(1), 2000104)), 10, 9223372036854775807u, 9223372036854775808u, "i64", &err); if (UNLIKELY(err.kind)) goto failed; r; });
    before_ = v12_0;
    after_ = v12_1;
    }
    if ((dict$str$disk$Change_$find(&net_, (*list$str$at(&parts_, INT64_C(2), 2000105))) != NULL)) {
    {
    int64_t v13_0 = after_;
    (*dict$str$disk$Change_$at(&net_, (*list$str$at(&parts_, INT64_C(2), 2000106)), 2000106)).after_ = v13_0;
    }
    } else {
    {
    disk$Change_ v14_0 = ((disk$Change_){.before_ = before_, .after_ = after_});
    *dict$str$disk$Change_$put(&net_, (*list$str$at(&parts_, INT64_C(2), 2000108))) = v14_0;
    }
    }
    } }
    } }
    ret = ((tuple2$dict$str$disk$Change_$i64){dict$str$disk$Change_$take(&net_), start_});
    goto done;
    goto done;
failed:; *raised = err;
done:;
    dict$str$disk$Change_$drop(&net_);
    str$drop(&t4);
    list$disk$File_$drop(&t5);
    list$str$drop(&t7);
    str$drop(&t10);
    list$str$drop(&parts_);
    return ret;
}
static str disk$size_text_(int64_t size_) {
    rt_error err = {0};
    double amount_ = {0};
    str sign_ = {0};
    str ret = {0};
    {
    double v1_0 = fabs((double)(size_));
    amount_ = v1_0;
    }
    {
    str v2_0 = str$clone(&(*((size_ < INT64_C(0)) ? &s$12 : &s$13)));
    str$set(&sign_, v2_0);
    }
    if ((amount_ >= 1000000000.0)) {
    ret = ({     str *v3 = &sign_;     double v4 = ((double)amount_ / (double)1000000000.0); rt_text o = {0}, *out = &o; rt_put(out, (*v3)); rt_put_fixed(out, (double)v4, 1); rt_put(out, s$14); rt_finish(out); });
    goto done;
    } else {
    }
    if ((amount_ >= 1000000.0)) {
    ret = ({     str *v5 = &sign_;     double v6 = ((double)amount_ / (double)1000000.0); rt_text o = {0}, *out = &o; rt_put(out, (*v5)); rt_put_fixed(out, (double)v6, 1); rt_put(out, s$15); rt_finish(out); });
    goto done;
    } else {
    }
    ret = ({     str *v7 = &sign_;     double v8 = ((double)amount_ / (double)1000.0); rt_text o = {0}, *out = &o; rt_put(out, (*v7)); rt_put_fixed(out, (double)v8, 0); rt_put(out, s$16); rt_finish(out); });
    goto done;
done:;
    str$drop(&sign_);
    return ret;
}
static str disk$ago_(int64_t seconds_) {
    rt_error err = {0};
    str ret = {0};
    if ((seconds_ < INT64_C(7200))) {
    ret = ({     int64_t v1 = rt_floordiv(seconds_, INT64_C(60), 2000122); rt_text o = {0}, *out = &o; int64_t$show(out, v1); rt_put(out, s$17); rt_finish(out); });
    goto done;
    } else {
    }
    ret = ((seconds_ < INT64_C(172800)) ? ({     int64_t v2 = rt_floordiv(seconds_, INT64_C(3600), 2000123); rt_text o = {0}, *out = &o; int64_t$show(out, v2); rt_put(out, s$18); rt_finish(out); }) : ({     int64_t v3 = rt_floordiv(seconds_, INT64_C(86400), 2000123); rt_text o = {0}, *out = &o; int64_t$show(out, v3); rt_put(out, s$19); rt_finish(out); }));
    goto done;
done:;
    return ret;
}
static str disk$short_(str *restrict path_, str *restrict home_) {
    rt_error err = {0};
    str t2 = {0};
    str text_ = {0};
    str t3 = {0};
    str t4 = {0};
    str t5 = {0};
    str ret = {0};
    {
    str v1_0 = (disk$inside_(&(*path_), &(*home_)) ? rt_concat(s$20, (*str$set(&t2, str$slice((*path_), rt_length((*home_)), INT64_MAX)))) : str$clone(&(*path_)));
    str$set(&text_, v1_0);
    }
    ret = ((rt_length(text_) <= INT64_C(90)) ? str$clone(&text_) : rt_concat((*str$set(&t4, rt_concat((*str$set(&t3, str$slice(text_, 0, INT64_C(40)))), s$21))), (*str$set(&t5, str$slice(text_, (-INT64_C(45)), INT64_MAX)))));
    goto done;
done:;
    str$drop(&t2);
    str$drop(&text_);
    str$drop(&t3);
    str$drop(&t4);
    str$drop(&t5);
    return ret;
}
static str disk$place_(str *restrict path_, list$str *restrict folders_) {
    rt_error err = {0};
    list$str t3 = {0};
    int64_t depth_ = {0};
    list$str parts_ = {0};
    list$str t5 = {0};
    str ret = {0};
    { list$str *l1 = &(*folders_);
    int64_t b1 = 0, e1 = l1->len;
    for (int64_t c1 = b1; c1 < e1; c1++) {
    str *folder_ = &l1->data[c1];
    if (disk$inside_(&(*path_), &(*folder_))) {
    {
    int64_t v2_0 = rt_add((*list$str$set(&t3, rt_split((*folder_), s$2, -1, 2000133))).len, INT64_C(2), 2000133);
    depth_ = v2_0;
    }
    {
    list$str v4_0 = rt_split((*path_), s$2, -1, 2000134);
    list$str$set(&parts_, v4_0);
    }
    ret = rt_join(s$2, (*({ t5 = list$str$slice(&parts_, 0, ({ int64_t a = depth_; int64_t b = rt_sub(parts_.len, INT64_C(1), 2000135); b < a ? b : a; })); &t5; })));
    goto done;
    } else {
    }
    } }
    ret = str$clone(&(*path_));
    goto done;
done:;
    list$str$drop(&t3);
    list$str$drop(&parts_);
    return ret;
}
static int tuple3$i64$i64$str$cmp(tuple3$i64$i64$str a, tuple3$i64$i64$str b) { int c; c = int64_t$cmp(a.f0_, b.f0_); if (c) return c; c = int64_t$cmp(a.f1_, b.f1_); if (c) return c; c = str$cmp(a.f2_, b.f2_); if (c) return c; return 0; }
static void disk$show_changes_(str *restrict data_, str *restrict home_, list$str *restrict folders_, int64_t hours_, rt_error *raised) {
    rt_error err = {0};
    dict$str$disk$Change_ net_ = {0};
    int64_t start_ = {0};
    dict$str$disk$Group_ groups_ = {0};
    list$tuple2$i64$str new_ = {0};
    list$tuple2$i64$str gone_ = {0};
    dict$str$i64 arrived_ = {0};
    str key_ = {0};
    list$str t11 = {0};
    str t13 = {0};
    str t20 = {0};
    list$tuple3$i64$i64$str t28 = {0};
    list$tuple3$i64$i64$str t29 = {0};
    list$tuple3$i64$i64$str order_ = {0};
    disk$Group_ g_ = {0};
    str t33 = {0};
    str t38 = {0};
    list$str t45 = {0};
    str t47 = {0};
    list$tuple2$i64$str t48 = {0};
    list$tuple2$i64$str lost_ = {0};
    { tuple2$dict$str$disk$Change_$i64 u1 = ({ tuple2$dict$str$disk$Change_$i64 r = disk$net_changes_(&(*data_), rt_sub(disk$now_(), rt_mul(hours_, INT64_C(3600), 2000139), 2000139), &err); if (UNLIKELY(err.kind)) goto failed; r; });
    dict$str$disk$Change_$set(&net_, u1.f0_);
    start_ = u1.f1_;
    }
    {
    dict$str$disk$Group_ v2_0 = ((dict$str$disk$Group_){0});
    dict$str$disk$Group_$set(&groups_, v2_0);
    }
    {
    list$tuple2$i64$str v3_0 = ((list$tuple2$i64$str){0});
    list$tuple2$i64$str$set(&new_, v3_0);
    }
    {
    list$tuple2$i64$str v4_0 = ((list$tuple2$i64$str){0});
    list$tuple2$i64$str$set(&gone_, v4_0);
    }
    {
    dict$str$i64 v5_0 = ((dict$str$i64){0});
    dict$str$i64$set(&arrived_, v5_0);
    }
    { dict$str$disk$Change_ *l6 = &net_;
    int64_t i6 = 0;
    for (int64_t c6 = dict$str$disk$Change_$next(l6, 0); c6 < l6->used; c6 = dict$str$disk$Change_$next(l6, c6 + 1), i6++) {
    str *path_ = &l6->entries[c6].key;
    disk$Change_ *change_ = &l6->entries[c6].value;
    if ((((*change_).before_ < INT64_C(0)) && ((*change_).after_ < INT64_C(0)))) {
    continue;
    } else {
    }
    {
    str v7_0 = disk$place_(&(*path_), &(*folders_));
    str$set(&key_, v7_0);
    }
    if ((!(dict$str$disk$Group_$find(&groups_, key_) != NULL))) {
    {
    disk$Group_ v8_0 = ((disk$Group_){.new_ = INT64_C(0), .gone_ = INT64_C(0), .changed_ = INT64_C(0), .grown_ = INT64_C(0)});
    *dict$str$disk$Group_$put(&groups_, key_) = v8_0;
    }
    } else {
    }
    if (((*change_).before_ < INT64_C(0))) {
    { int64_t *p9 = &(*dict$str$disk$Group_$at(&groups_, key_, 2000151)).new_;
    *p9 = rt_add((*p9), INT64_C(1), 2000151); }
    (void)(list$tuple2$i64$str$append(&new_, ((tuple2$i64$str){rt_sub(0, (*change_).after_, 2000152), str$clone(&(*path_))})));
    {
    int64_t v14_0 = INT64_C(1);
    *dict$str$i64$put(&arrived_, (*str$set(&t13, ({     int64_t v15 = (*change_).after_;     str *v16 = &(*list$str$end(&(*list$str$set(&t11, rt_split((*path_), s$2, -1, 2000153))), INT64_C(1), 2000153)); rt_text o = {0}, *out = &o; int64_t$show(out, v15); rt_put(out, s$1); rt_put(out, (*v16)); rt_finish(out); })))) = v14_0;
    }
    } else {
    if (((*change_).after_ < INT64_C(0))) {
    { int64_t *p17 = &(*dict$str$disk$Group_$at(&groups_, key_, 2000155)).gone_;
    *p17 = rt_add((*p17), INT64_C(1), 2000155); }
    (void)(list$tuple2$i64$str$append(&gone_, ((tuple2$i64$str){rt_sub(0, (*change_).before_, 2000156), str$clone(&(*path_))})));
    } else {
    { int64_t *p18 = &(*dict$str$disk$Group_$at(&groups_, key_, 2000158)).changed_;
    *p18 = rt_add((*p18), INT64_C(1), 2000158); }
    }
    }
    { int64_t *p19 = &(*dict$str$disk$Group_$at(&groups_, key_, 2000159)).grown_;
    *p19 = rt_add((*p19), rt_sub(({ int64_t a = (*change_).after_; int64_t b = INT64_C(0); b > a ? b : a; }), ({ int64_t a = (*change_).before_; int64_t b = INT64_C(0); b > a ? b : a; }), 2000159), 2000159); }
    } }
    {
    str *v21 = &(*str$set(&t20, disk$ago_(({ int64_t a = rt_sub(disk$now_(), start_, 2000160); int64_t b = INT64_C(0); b > a ? b : a; }))));
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$22);
    rt_put(out, (*v21));
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    if ((groups_.len == INT64_C(0))) {
    {
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$23);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    goto done;
    } else {
    }
    {
    str *v22 = &s$24;
    str *v23 = &s$25;
    str *v24 = &s$26;
    str *v25 = &s$27;
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$0);
    { int64_t from = out->len; rt_put(out, (*v22)); rt_pad(out, from, 12, true); }
    rt_put(out, s$1);
    { int64_t from = out->len; rt_put(out, (*v23)); rt_pad(out, from, 8, true); }
    rt_put(out, s$1);
    { int64_t from = out->len; rt_put(out, (*v24)); rt_pad(out, from, 8, true); }
    rt_put(out, s$1);
    { int64_t from = out->len; rt_put(out, (*v25)); rt_pad(out, from, 8, true); }
    rt_put(out, s$28);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    {
    list$tuple3$i64$i64$str v26_0 = ({ list$tuple3$i64$i64$str$set(&t29, ({ list$tuple3$i64$i64$str$drop(&t28);     { dict$str$disk$Group_ *l27 = &groups_;     int64_t i27 = 0;     for (int64_t c27 = dict$str$disk$Group_$next(l27, 0); c27 < l27->used; c27 = dict$str$disk$Group_$next(l27, c27 + 1), i27++) {     str *key_ = &l27->entries[c27].key;     disk$Group_ *g_ = &l27->entries[c27].value;     list$tuple3$i64$i64$str$append(&t28, ((tuple3$i64$i64$str){rt_sub(0, rt_abs((*g_).grown_, 2000165), 2000165), rt_sub(0, rt_add(rt_add((*g_).new_, (*g_).gone_, 2000165), (*g_).changed_, 2000165), 2000165), str$clone(&(*key_))}));     } } list$tuple3$i64$i64$str$take(&t28); })); list$tuple3$i64$i64$str$arrange(&t29, tuple3$i64$i64$str$order(t29.data, t29.len)); list$tuple3$i64$i64$str$take(&t29); });
    list$tuple3$i64$i64$str$set(&order_, v26_0);
    }
    { list$tuple3$i64$i64$str *l30 = &order_;
    int64_t b30 = 0, e30 = rt_clamp(INT64_C(15), l30->len);
    for (int64_t c30 = b30; c30 < e30; c30++) {
    int64_t __ = l30->data[c30].f0_;
    int64_t __31 = l30->data[c30].f1_;
    str *key_ = &l30->data[c30].f2_;
    {
    disk$Group_ v32_0 = (*dict$str$disk$Group_$at(&groups_, (*key_), 2000167));
    g_ = v32_0;
    }
    {
    str *v34 = &(*str$set(&t33, disk$size_text_(g_.grown_)));
    int64_t v35 = g_.new_;
    int64_t v36 = g_.gone_;
    int64_t v37 = g_.changed_;
    str *v39 = &(*str$set(&t38, disk$short_(&(*key_), &(*home_))));
    rt_text *out = &rt_out; out->len = 0;
    { int64_t from = out->len; rt_put(out, (*v34)); rt_pad(out, from, 12, true); }
    rt_put(out, s$1);
    { int64_t from = out->len; int64_t$show(out, v35); rt_pad(out, from, 8, true); }
    rt_put(out, s$1);
    { int64_t from = out->len; int64_t$show(out, v36); rt_pad(out, from, 8, true); }
    rt_put(out, s$1);
    { int64_t from = out->len; int64_t$show(out, v37); rt_pad(out, from, 8, true); }
    rt_put(out, s$29);
    rt_put(out, (*v39));
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } }
    if ((order_.len > INT64_C(15))) {
    {
    str *v40 = &s$13;
    int64_t v41 = rt_sub(order_.len, INT64_C(15), 2000170);
    rt_text *out = &rt_out; out->len = 0;
    { int64_t from = out->len; rt_put(out, (*v40)); rt_pad(out, from, 12, true); }
    rt_put(out, s$30);
    int64_t$show(out, v41);
    rt_put(out, s$31);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } else {
    }
    {
    list$tuple2$i64$str v42_0 = ({ list$tuple2$i64$str$drop(&t48);     { list$tuple2$i64$str *l43 = &gone_;     int64_t b43 = 0, e43 = l43->len;     for (int64_t c43 = b43; c43 < e43; c43++) {     int64_t size_ = l43->data[c43].f0_;     str *path_ = &l43->data[c43].f1_;     if (!((!(dict$str$i64$find(&arrived_, (*str$set(&t47, ({     int64_t v44 = rt_sub(0, size_, 2000171);     str *v46 = &(*list$str$end(&(*list$str$set(&t45, rt_split((*path_), s$2, -1, 2000171))), INT64_C(1), 2000171)); rt_text o = {0}, *out = &o; int64_t$show(out, v44); rt_put(out, s$1); rt_put(out, (*v46)); rt_finish(out); })))) != NULL)))) continue;     list$tuple2$i64$str$append(&t48, ((tuple2$i64$str){size_, str$clone(&(*path_))}));     } } list$tuple2$i64$str$take(&t48); });
    list$tuple2$i64$str$set(&lost_, v42_0);
    }
    if ((lost_.len < gone_.len)) {
    {
    int64_t v49 = rt_sub(gone_.len, lost_.len, 2000173);
    int64_t v50 = gone_.len;
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$0);
    int64_t$show(out, v49);
    rt_put(out, s$32);
    int64_t$show(out, v50);
    rt_put(out, s$33);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } else {
    }
    (void)(disk$show_largest_(&s$34, &lost_, &(*home_)));
    (void)(disk$show_largest_(&s$35, &new_, &(*home_)));
    goto done;
failed:; *raised = err;
done:;
    dict$str$disk$Change_$drop(&net_);
    dict$str$disk$Group_$drop(&groups_);
    list$tuple2$i64$str$drop(&new_);
    list$tuple2$i64$str$drop(&gone_);
    dict$str$i64$drop(&arrived_);
    str$drop(&key_);
    list$str$drop(&t11);
    str$drop(&t13);
    str$drop(&t20);
    list$tuple3$i64$i64$str$drop(&t28);
    list$tuple3$i64$i64$str$drop(&t29);
    list$tuple3$i64$i64$str$drop(&order_);
    str$drop(&t33);
    str$drop(&t38);
    list$str$drop(&t45);
    str$drop(&t47);
    list$tuple2$i64$str$drop(&t48);
    list$tuple2$i64$str$drop(&lost_);
}
static int tuple2$i64$str$cmp(tuple2$i64$str a, tuple2$i64$str b) { int c; c = int64_t$cmp(a.f0_, b.f0_); if (c) return c; c = str$cmp(a.f1_, b.f1_); if (c) return c; return 0; }
static void disk$show_largest_(str *restrict title_, list$tuple2$i64$str *restrict files_, str *restrict home_) {
    rt_error err = {0};
    list$tuple2$i64$str t3 = {0};
    list$tuple2$i64$str t4 = {0};
    str t5 = {0};
    str t7 = {0};
    if (((*files_).len > INT64_C(0))) {
    {
    str *v1 = &(*title_);
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$0);
    rt_put(out, (*v1));
    rt_put(out, s$36);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    { list$tuple2$i64$str *l2 = &(*list$tuple2$i64$str$set(&t4, ({ list$tuple2$i64$str$set(&t3, list$tuple2$i64$str$clone(&(*files_))); list$tuple2$i64$str$arrange(&t3, tuple2$i64$str$order(t3.data, t3.len)); list$tuple2$i64$str$take(&t3); })));
    int64_t b2 = 0, e2 = rt_clamp(INT64_C(10), l2->len);
    for (int64_t c2 = b2; c2 < e2; c2++) {
    int64_t size_ = l2->data[c2].f0_;
    str *path_ = &l2->data[c2].f1_;
    {
    str *v6 = &(*str$set(&t5, disk$size_text_(rt_sub(0, size_, 2000181))));
    str *v8 = &(*str$set(&t7, disk$short_(&(*path_), &(*home_))));
    rt_text *out = &rt_out; out->len = 0;
    { int64_t from = out->len; rt_put(out, (*v6)); rt_pad(out, from, 12, true); }
    rt_put(out, s$29);
    rt_put(out, (*v8));
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } }
    } else {
    }
done:;
    list$tuple2$i64$str$drop(&t3);
    list$tuple2$i64$str$drop(&t4);
    str$drop(&t5);
    str$drop(&t7);
}
static void disk$show_big_(str *restrict folder_, str *restrict home_, rt_error *raised) {
    rt_error err = {0};
    dict$str$i64 sizes_ = {0};
    int64_t total_ = {0};
    int64_t closed_ = {0};
    int64_t depth_ = {0};
    list$disk$File_ t6 = {0};
    str t9 = {0};
    list$str parts_ = {0};
    str name_ = {0};
    str t13 = {0};
    str t15 = {0};
    list$tuple2$i64$str t19 = {0};
    list$tuple2$i64$str t20 = {0};
    list$tuple2$i64$str order_ = {0};
    list$str t24 = {0};
    list$str t25 = {0};
    str bar_ = {0};
    str t26 = {0};
    {
    dict$str$i64 v1_0 = ((dict$str$i64){0});
    dict$str$i64$set(&sizes_, v1_0);
    }
    {
    int64_t v2_0 = INT64_C(0);
    total_ = v2_0;
    }
    {
    int64_t v3_0 = INT64_C(0);
    closed_ = v3_0;
    }
    {
    int64_t v4_0 = INT64_C(0);
    depth_ = v4_0;
    }
    { list$disk$File_ *l5 = &(*list$disk$File_$set(&t6, ({ list$disk$File_ r = disk$scan_(&(*folder_), &err); if (UNLIKELY(err.kind)) goto failed; r; })));
    int64_t b5 = 0, e5 = l5->len;
    for (int64_t c5 = b5; c5 < e5; c5++) {
    disk$File_ *f_ = &l5->data[c5];
    if (((*f_).size_ < INT64_C(0))) {
    { int64_t *p7 = &closed_;
    *p7 = rt_add((*p7), INT64_C(1), 2000190); }
    continue;
    } else {
    }
    {
    list$str v8_0 = rt_split((*str$set(&t9, str$slice((*f_).path_, rt_length((*folder_)), INT64_MAX))), s$2, INT64_C(2), 2000192);
    list$str$set(&parts_, v8_0);
    }
    {
    str v10_0 = ((parts_.len > INT64_C(2)) ? rt_concat((*list$str$at(&parts_, INT64_C(1), 2000193)), s$2) : str$clone(&s$37));
    str$set(&name_, v10_0);
    }
    {
    int64_t v11_0 = rt_add(({ str k = name_; int64_t o = INT64_C(0), *p = dict$str$i64$find(&sizes_, k); p ? *p : o; }), (*f_).size_, 2000194);
    *dict$str$i64$put(&sizes_, name_) = v11_0;
    }
    { int64_t *p12 = &total_;
    *p12 = rt_add((*p12), (*f_).size_, 2000195); }
    } }
    {
    str *v14 = &(*str$set(&t13, disk$size_text_(total_)));
    str *v16 = &(*str$set(&t15, disk$short_(&(*folder_), &(*home_))));
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, (*v14));
    rt_put(out, s$38);
    rt_put(out, (*v16));
    rt_put(out, s$0);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    {
    list$tuple2$i64$str v17_0 = ({ list$tuple2$i64$str$set(&t20, ({ list$tuple2$i64$str$drop(&t19);     { dict$str$i64 *l18 = &sizes_;     int64_t i18 = 0;     for (int64_t c18 = dict$str$i64$next(l18, 0); c18 < l18->used; c18 = dict$str$i64$next(l18, c18 + 1), i18++) {     str *name_ = &l18->entries[c18].key;     int64_t size_ = l18->entries[c18].value;     list$tuple2$i64$str$append(&t19, ((tuple2$i64$str){rt_sub(0, size_, 2000197), str$clone(&(*name_))}));     } } list$tuple2$i64$str$take(&t19); })); list$tuple2$i64$str$arrange(&t20, tuple2$i64$str$order(t20.data, t20.len)); list$tuple2$i64$str$take(&t20); });
    list$tuple2$i64$str$set(&order_, v17_0);
    }
    { list$tuple2$i64$str *l21 = &order_;
    int64_t b21 = 0, e21 = rt_clamp(INT64_C(20), l21->len);
    for (int64_t c21 = b21; c21 < e21; c21++) {
    int64_t size_ = l21->data[c21].f0_;
    str *name_ = &l21->data[c21].f1_;
    {
    str v22_0 = rt_join(s$39, (*list$str$set(&t25, ({ list$str$drop(&t24);     for (int64_t c23 = 0, e23 = rt_add(INT64_C(1), rt_floordiv(rt_mul(size_, INT64_C(30), 2000199), ({ int64_t a = (*list$tuple2$i64$str$at(&order_, INT64_C(0), 2000199)).f0_; int64_t b = (-INT64_C(1)); b < a ? b : a; }), 2000199), 2000199); c23 < e23; c23++) {     list$str$append(&t24, str$clone(&s$13));     } list$str$take(&t24); }))));
    str$set(&bar_, v22_0);
    }
    {
    str *v27 = &(*str$set(&t26, disk$size_text_(rt_sub(0, size_, 2000200))));
    str *v28 = &(*name_);
    str *v29 = &bar_;
    rt_text *out = &rt_out; out->len = 0;
    { int64_t from = out->len; rt_put(out, (*v27)); rt_pad(out, from, 12, true); }
    rt_put(out, s$29);
    { int64_t from = out->len; rt_put(out, (*v28)); rt_pad(out, from, 40, false); }
    rt_put(out, s$1);
    rt_put(out, (*v29));
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } }
    if ((closed_ > INT64_C(0))) {
    {
    int64_t v30 = closed_;
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$0);
    int64_t$show(out, v30);
    rt_put(out, s$40);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } else {
    }
    goto done;
failed:; *raised = err;
done:;
    dict$str$i64$drop(&sizes_);
    list$disk$File_$drop(&t6);
    str$drop(&t9);
    list$str$drop(&parts_);
    str$drop(&name_);
    str$drop(&t13);
    str$drop(&t15);
    list$tuple2$i64$str$drop(&t19);
    list$tuple2$i64$str$drop(&t20);
    list$tuple2$i64$str$drop(&order_);
    list$str$drop(&t24);
    list$str$drop(&t25);
    str$drop(&bar_);
    str$drop(&t26);
}
static void disk$test_inside_(rt_error *raised) {
    rt_error err = {0};
    if (!((disk$inside_(&s$41, &s$42) && disk$inside_(&s$42, &s$42) && disk$inside_(&s$42, &s$2)))) rt_stop(2000205, "%s", "assert failed: inside(\042/a/b\042, \042/a\042) and inside(\042/a\042, \042/a\042) and inside(\042/a\042, \042/\042)");
    if (!(((!disk$inside_(&s$43, &s$42)) && (!disk$inside_(&s$2, &s$42))))) rt_stop(2000206, "%s", "assert failed: not inside(\042/ab\042, \042/a\042) and not inside(\042/\042, \042/a\042)");
    goto done;
failed:; *raised = err;
done:;
}
static bool list$str$eq(list$str a, list$str b) { if (a.len != b.len) return false; for (int64_t i = 0; i < a.len; i++) if (!str$eq(a.data[i], b.data[i])) return false; return true; }
static void disk$test_compare_(rt_error *raised) {
    rt_error err = {0};
    list$disk$File_ old_ = {0};
    list$str diary_ = {0};
    list$disk$File_ files_ = {0};
    list$str t4 = {0};
    list$str t6 = {0};
    list$str t7 = {0};
    list$str t8 = {0};
    {
    list$disk$File_ v1_0 = list$disk$File_$from((disk$File_[]){((disk$File_){.path_ = str$clone(&s$44), .size_ = INT64_C(1), .time_ = INT64_C(1)}), ((disk$File_){.path_ = str$clone(&s$45), .size_ = INT64_C(2), .time_ = INT64_C(1)}), ((disk$File_){.path_ = str$clone(&s$46), .size_ = INT64_C(3), .time_ = INT64_C(1)}), ((disk$File_){.path_ = str$clone(&s$47), .size_ = INT64_C(4), .time_ = INT64_C(1)})}, 4);
    list$disk$File_$set(&old_, v1_0);
    }
    {
    list$str v2_0 = ((list$str){0});
    list$str$set(&diary_, v2_0);
    }
    {
    list$disk$File_ v3_0 = disk$compare_(&old_, list$disk$File_$from((disk$File_[]){((disk$File_){.path_ = str$clone(&s$44), .size_ = INT64_C(1), .time_ = INT64_C(1)}), ((disk$File_){.path_ = str$clone(&s$46), .size_ = INT64_C(3), .time_ = INT64_C(2)}), ((disk$File_){.path_ = str$clone(&s$48), .size_ = INT64_C(5), .time_ = INT64_C(1)}), ((disk$File_){.path_ = str$clone(&s$49), .size_ = (-INT64_C(1)), .time_ = INT64_C(0)})}, 4), &diary_);
    list$disk$File_$set(&files_, v3_0);
    }
    if (!((list$str$eq(diary_, (*list$str$set(&t4, list$str$from((str[]){str$clone(&s$50), str$clone(&s$51), str$clone(&s$52)}, 3))))))) rt_stop(2000212, "%s", "assert failed: diary == [\0422 -1 /x/b\042, \0423 3 /x/c\042, \042-1 5 /x/new\042]");
    if (!((list$str$eq((*list$str$set(&t7, ({ list$str$drop(&t6);     { list$disk$File_ *l5 = &files_;     int64_t b5 = 0, e5 = l5->len;     for (int64_t c5 = b5; c5 < e5; c5++) {     disk$File_ *f_ = &l5->data[c5];     list$str$append(&t6, str$clone(&(*f_).path_));     } } list$str$take(&t6); }))), (*list$str$set(&t8, list$str$from((str[]){str$clone(&s$44), str$clone(&s$46), str$clone(&s$48), str$clone(&s$49), str$clone(&s$47)}, 5))))))) rt_stop(2000213, "%s", "assert failed: [f.path for f in files] == [\042/x/a\042, \042/x/c\042, \042/x/new\042, \042/x/shut\042, \042/x/shut/d\042]");
    goto done;
failed:; *raised = err;
done:;
    list$disk$File_$drop(&old_);
    list$str$drop(&diary_);
    list$disk$File_$drop(&files_);
    list$str$drop(&t4);
    list$str$drop(&t6);
    list$str$drop(&t7);
    list$str$drop(&t8);
}
static void disk$test_texts_(rt_error *raised) {
    rt_error err = {0};
    str t1 = {0};
    str t2 = {0};
    str t3 = {0};
    str t4 = {0};
    str t5 = {0};
    list$str t6 = {0};
    str t7 = {0};
    list$str t8 = {0};
    str t9 = {0};
    if (!(((str$eq((*str$set(&t1, disk$size_text_((-INT64_C(2500000000))))), s$53)) && (str$eq((*str$set(&t2, disk$size_text_(INT64_C(4096)))), s$54))))) rt_stop(2000216, "%s", "assert failed: size_text(-2500000000) == \042-2.5 GB\042 and size_text(4096) == \0424 kB\042");
    if (!(((str$eq((*str$set(&t3, disk$ago_(INT64_C(600)))), s$55)) && (str$eq((*str$set(&t4, disk$ago_(INT64_C(90000)))), s$56)) && (str$eq((*str$set(&t5, disk$ago_(INT64_C(864000)))), s$57))))) rt_stop(2000217, "%s", "assert failed: ago(600) == \04210 minutes\042 and ago(90000) == \04225 hours\042 and ago(864000) == \04210 days\042");
    if (!(((str$eq((*str$set(&t7, disk$place_(&s$58, &(*list$str$set(&t6, list$str$from((str[]){str$clone(&s$59)}, 1)))))), s$60)) && (str$eq((*str$set(&t9, disk$place_(&s$61, &(*list$str$set(&t8, list$str$from((str[]){str$clone(&s$59)}, 1)))))), s$59))))) rt_stop(2000218, "%s", "assert failed: place(\042/h/P/a/b/c/d\042, [\042/h/P\042]) == \042/h/P/a/b\042 and place(\042/h/P/a\042, [\042/h/P\042]) == \042/h/P\042");
    goto done;
failed:; *raised = err;
done:;
    str$drop(&t1);
    str$drop(&t2);
    str$drop(&t3);
    str$drop(&t4);
    str$drop(&t5);
    list$str$drop(&t6);
    str$drop(&t7);
    list$str$drop(&t8);
    str$drop(&t9);
}
static dict$str$bool copies$names_(str *restrict text_) {
    rt_error err = {0};
    dict$str$bool found_ = {0};
    str t3 = {0};
    dict$str$bool ret = {0};
    {
    dict$str$bool v1_0 = ((dict$str$bool){0});
    dict$str$bool$set(&found_, v1_0);
    }
    { rt_cut l2 = rt_start((*str$set(&t3, str$clone(&(*text_)))), RT_SPACE, -1, 1000018); str s2;
    for (int64_t i2 = 0; rt_next_part(&l2, &s2); i2++) {
    str *name_ = &s2;
    {
    bool v4_0 = true;
    *dict$str$bool$put(&found_, (*name_)) = v4_0;
    }
    } }
    ret = dict$str$bool$take(&found_);
    goto done;
done:;
    dict$str$bool$drop(&found_);
    str$drop(&t3);
    return ret;
}
static dict$str$str copies$git_projects_(list$disk$File_ *restrict files_) {
    rt_error err = {0};
    dict$str$str projects_ = {0};
    str root_ = {0};
    str t5 = {0};
    str t8 = {0};
    str t11 = {0};
    str text_ = {0};
    str t13 = {0};
    list$str t14 = {0};
    str original_ = {0};
    str t16 = {0};
    IoError_ t17 = {0};
    dict$str$str ret = {0};
    {
    dict$str$str v1_0 = ((dict$str$str){0});
    dict$str$str$set(&projects_, v1_0);
    }
    { list$disk$File_ *l2 = &(*files_);
    int64_t b2 = 0, e2 = l2->len;
    for (int64_t c2 = b2; c2 < e2; c2++) {
    disk$File_ *f_ = &l2->data[c2];
    if (rt_endswith((*f_).path_, s$62)) {
    {
    str v3_0 = str$slice((*f_).path_, 0, rt_sub(rt_length((*f_).path_), rt_length(s$62), 1000027));
    str$set(&root_, v3_0);
    }
    {
    str$set(&t5, str$clone(&root_));
    str$set(dict$str$str$put(&projects_, root_), str$take(&t5));
    }
    } else {
    if ((rt_endswith((*f_).path_, s$63) && ((*f_).size_ >= INT64_C(0)))) {
    {
    str v6_0 = str$slice((*f_).path_, 0, rt_sub(rt_length((*f_).path_), rt_length(s$63), 1000030));
    str$set(&root_, v6_0);
    }
    {
    str$set(&t8, str$clone(&root_));
    str$set(dict$str$str$put(&projects_, root_), str$take(&t8));
    }
    {
    str v10_0 = rt_strip((*str$set(&t11, ({ str r = rt_read_file((*f_).path_, true, &err); if (UNLIKELY(err.kind)) goto caught9; r; }))), RT_SPACE);
    str$set(&text_, v10_0);
    }
    if ((rt_startswith(text_, s$64) && ({ str x = s$65; rt_find(text_, x) != NULL; }))) {
    {
    str v12_0 = str$clone(&(*list$str$at(&(*list$str$set(&t14, rt_split((*str$set(&t13, str$slice(text_, rt_length(s$66), INT64_MAX))), s$65, -1, 1000035))), INT64_C(0), 1000035)));
    str$set(&original_, v12_0);
    }
    {
    str$set(&t16, (rt_endswith(original_, s$63) ? str$slice(original_, 0, rt_sub(rt_length(original_), rt_length(s$63), 1000036)) : str$clone(&original_)));
    str$set(dict$str$str$put(&projects_, root_), str$take(&t16));
    }
    } else {
    }
    goto end9;
    caught9:; 
    if (err.kind == 2) { IoError_ *e = err.value; IoError_$set(&t17, *e); free(e); err = (rt_error){0};
    continue;
    goto end9; }
    end9:;
    } else {
    }
    }
    } }
    ret = dict$str$str$take(&projects_);
    goto done;
done:;
    dict$str$str$drop(&projects_);
    str$drop(&root_);
    str$drop(&t5);
    str$drop(&t8);
    str$drop(&t11);
    str$drop(&text_);
    str$drop(&t13);
    list$str$drop(&t14);
    str$drop(&original_);
    str$drop(&t16);
    IoError_$drop(&t17);
    return ret;
}
static str copies$place_of_(str *restrict path_, dict$str$str *restrict projects_, list$str *restrict folders_) {
    rt_error err = {0};
    list$str parts_ = {0};
    list$str t4 = {0};
    str folder_ = {0};
    str ret = {0};
    {
    list$str v1_0 = rt_split((*path_), s$2, -1, 1000042);
    list$str$set(&parts_, v1_0);
    }
    for (int64_t c2 = rt_sub(parts_.len, INT64_C(1), 1000043), e2 = INT64_C(1), s2 = rt_step((-INT64_C(1)), 1000043); s2 > 0 ? c2 < e2 : c2 > e2; c2 = rt_next(c2, s2)) {
    {
    str v3_0 = rt_join(s$2, (*({ t4 = list$str$slice(&parts_, 0, c2); &t4; })));
    str$set(&folder_, v3_0);
    }
    if ((dict$str$str$find(&(*projects_), folder_) != NULL)) {
    ret = str$clone(&folder_);
    goto done;
    } else {
    }
    }
    ret = disk$place_(&(*path_), &(*folders_));
    goto done;
done:;
    list$str$drop(&parts_);
    str$drop(&folder_);
    return ret;
}
static list$copies$Document_ copies$documents_(list$disk$File_ *restrict files_, dict$str$str *restrict projects_, list$str *restrict folders_) {
    rt_error err = {0};
    dict$str$bool kinds_ = {0};
    dict$str$bool made_ = {0};
    list$copies$Document_ found_ = {0};
    list$str parts_ = {0};
    str name_ = {0};
    list$str t7 = {0};
    list$str t9 = {0};
    list$str t10 = {0};
    list$copies$Document_ ret = {0};
    {
    dict$str$bool v1_0 = copies$names_(&s$67);
    dict$str$bool$set(&kinds_, v1_0);
    }
    {
    dict$str$bool v2_0 = copies$names_(&s$68);
    dict$str$bool$set(&made_, v2_0);
    }
    {
    list$copies$Document_ v3_0 = ((list$copies$Document_){0});
    list$copies$Document_$set(&found_, v3_0);
    }
    { list$disk$File_ *l4 = &(*files_);
    int64_t b4 = 0, e4 = l4->len;
    for (int64_t c4 = b4; c4 < e4; c4++) {
    disk$File_ *f_ = &l4->data[c4];
    {
    list$str v5_0 = rt_split((*f_).path_, s$2, -1, 1000054);
    list$str$set(&parts_, v5_0);
    }
    {
    str v6_0 = rt_lower((*list$str$end(&parts_, INT64_C(1), 1000055)), rt_lower_map, 1434);
    str$set(&name_, v6_0);
    }
    if ((((*f_).size_ <= INT64_C(0)) || (!({ str x = s$69; rt_find(name_, x) != NULL; })) || (!(dict$str$bool$find(&kinds_, (*list$str$end(&(*list$str$set(&t7, rt_split(name_, s$69, -1, 1000056))), INT64_C(1), 1000056))) != NULL)))) {
    continue;
    } else {
    }
    if (((*list$str$set(&t10, ({ list$str$drop(&t9);     { list$str *l8 = &parts_;     int64_t b8 = 0, e8 = l8->len;     for (int64_t c8 = b8; c8 < e8; c8++) {     str *part_ = &l8->data[c8];     if (!(((dict$str$bool$find(&made_, (*part_)) != NULL) || rt_endswith((*part_), s$70)))) continue;     list$str$append(&t9, str$clone(&(*part_)));     } } list$str$take(&t9); }))).len > INT64_C(0))) {
    continue;
    } else {
    }
    if (((found_.len > INT64_C(0)) && (str$eq((*list$copies$Document_$end(&found_, INT64_C(1), 1000060)).path_, (*f_).path_)))) {
    continue;
    } else {
    }
    (void)(list$copies$Document_$append(&found_, ((copies$Document_){.path_ = str$clone(&(*f_).path_), .size_ = (*f_).size_, .place_ = copies$place_of_(&(*f_).path_, &(*projects_), &(*folders_))})));
    } }
    ret = list$copies$Document_$take(&found_);
    goto done;
done:;
    dict$str$bool$drop(&kinds_);
    dict$str$bool$drop(&made_);
    list$copies$Document_$drop(&found_);
    list$str$drop(&parts_);
    str$drop(&name_);
    list$str$drop(&t7);
    list$str$drop(&t9);
    list$str$drop(&t10);
    return ret;
}
static tuple2$list$list$i64$i64 copies$same_(list$copies$Document_ *restrict docs_) {
    rt_error err = {0};
    dict$str$list$i64 groups_ = {0};
    int64_t failed_ = {0};
    str digest_ = {0};
    list$i64 t7 = {0};
    IoError_ t8 = {0};
    list$list$i64 t11 = {0};
    tuple2$list$list$i64$i64 ret = {0};
    {
    dict$str$list$i64 v1_0 = ((dict$str$list$i64){0});
    dict$str$list$i64$set(&groups_, v1_0);
    }
    {
    int64_t v2_0 = INT64_C(0);
    failed_ = v2_0;
    }
    { list$copies$Document_ *l3 = &(*docs_);
    int64_t b3 = 0, e3 = l3->len;
    for (int64_t c3 = b3; c3 < e3; c3++) {
    copies$Document_ *doc_ = &l3->data[c3];
    {
    str v5_0 = ({ str r = rt_sha256((*doc_).path_, &err); if (UNLIKELY(err.kind)) goto caught4; r; });
    str$set(&digest_, v5_0);
    }
    if ((!(dict$str$list$i64$find(&groups_, digest_) != NULL))) {
    {
    list$i64$set(&t7, ((list$i64){0}));
    list$i64$set(dict$str$list$i64$put(&groups_, digest_), list$i64$take(&t7));
    }
    } else {
    }
    (void)(list$i64$append(&(*dict$str$list$i64$at(&groups_, digest_, 1000074)), (c3 - b3)));
    goto end4;
    caught4:; 
    if (err.kind == 2) { IoError_ *e = err.value; IoError_$set(&t8, *e); free(e); err = (rt_error){0};
    { int64_t *p9 = &failed_;
    *p9 = rt_add((*p9), INT64_C(1), 1000076); }
    goto end4; }
    end4:;
    } }
    ret = ((tuple2$list$list$i64$i64){({ list$list$i64$drop(&t11);     { dict$str$list$i64 *l10 = &groups_;     int64_t i10 = 0;     for (int64_t c10 = dict$str$list$i64$next(l10, 0); c10 < l10->used; c10 = dict$str$list$i64$next(l10, c10 + 1), i10++) {     str *__ = &l10->entries[c10].key;     list$i64 *group_ = &l10->entries[c10].value;     list$list$i64$append(&t11, list$i64$clone(&(*group_)));     } } list$list$i64$take(&t11); }), failed_});
    goto done;
done:;
    dict$str$list$i64$drop(&groups_);
    str$drop(&digest_);
    list$i64$drop(&t7);
    IoError_$drop(&t8);
    list$list$i64$drop(&t11);
    return ret;
}
static dict$str$copies$Place_ copies$count_(list$copies$Document_ *restrict docs_, list$list$i64 *restrict groups_, dict$str$str *restrict projects_) {
    rt_error err = {0};
    dict$str$copies$Place_ places_ = {0};
    dict$str$i64 here_ = {0};
    copies$Place_ t8 = {0};
    list$str t11 = {0};
    list$str t12 = {0};
    list$str others_ = {0};
    dict$str$copies$Place_ ret = {0};
    {
    dict$str$copies$Place_ v1_0 = ((dict$str$copies$Place_){0});
    dict$str$copies$Place_$set(&places_, v1_0);
    }
    { list$list$i64 *l2 = &(*groups_);
    int64_t b2 = 0, e2 = l2->len;
    for (int64_t c2 = b2; c2 < e2; c2++) {
    list$i64 *group_ = &l2->data[c2];
    {
    dict$str$i64 v3_0 = ((dict$str$i64){0});
    dict$str$i64$set(&here_, v3_0);
    }
    { list$i64 *l4 = &(*group_);
    int64_t b4 = 0, e4 = l4->len;
    for (int64_t c4 = b4; c4 < e4; c4++) {
    int64_t i_ = l4->data[c4];
    {
    int64_t v5_0 = rt_add(({ str k = (*list$copies$Document_$at(&(*docs_), i_, 1000084)).place_; int64_t o = INT64_C(0), *p = dict$str$i64$find(&here_, k); p ? *p : o; }), INT64_C(1), 1000084);
    *dict$str$i64$put(&here_, (*list$copies$Document_$at(&(*docs_), i_, 1000084)).place_) = v5_0;
    }
    } }
    { dict$str$i64 *l6 = &here_;
    int64_t i6 = 0;
    for (int64_t c6 = dict$str$i64$next(l6, 0); c6 < l6->used; c6 = dict$str$i64$next(l6, c6 + 1), i6++) {
    str *name_ = &l6->entries[c6].key;
    int64_t times_ = l6->entries[c6].value;
    if ((!(dict$str$copies$Place_$find(&places_, (*name_)) != NULL))) {
    {
    copies$Place_$set(&t8, ((copies$Place_){.all_ = INT64_C(0), .elsewhere_ = INT64_C(0), .within_ = INT64_C(0), .others_ = ((dict$str$i64){0})}));
    copies$Place_$set(dict$str$copies$Place_$put(&places_, (*name_)), copies$Place_$take(&t8));
    }
    } else {
    }
    {
    list$str v9_0 = ({ list$str$drop(&t12);     { list$str *l10 = &(*list$str$set(&t11, ({ dict$str$i64 *d = &here_; list$str r = list$str$new(d->len); int64_t n = 0; for (int64_t i = dict$str$i64$next(d, 0); i < d->used; i = dict$str$i64$next(d, i + 1)) r.data[n++] = str$clone(&d->entries[i].key); r; })));     int64_t b10 = 0, e10 = l10->len;     for (int64_t c10 = b10; c10 < e10; c10++) {     str *other_ = &l10->data[c10];     if (!((!copies$on_purpose_(&(*name_), &(*other_), &(*projects_))))) continue;     list$str$append(&t12, str$clone(&(*other_)));     } } list$str$take(&t12); });
    list$str$set(&others_, v9_0);
    }
    { int64_t *p13 = &(*dict$str$copies$Place_$at(&places_, (*name_), 1000089)).all_;
    *p13 = rt_add((*p13), times_, 1000089); }
    { int64_t *p14 = &(*dict$str$copies$Place_$at(&places_, (*name_), 1000090)).within_;
    *p14 = rt_add((*p14), ((times_ > INT64_C(1)) ? times_ : INT64_C(0)), 1000090); }
    { int64_t *p15 = &(*dict$str$copies$Place_$at(&places_, (*name_), 1000091)).elsewhere_;
    *p15 = rt_add((*p15), ((others_.len > INT64_C(0)) ? times_ : INT64_C(0)), 1000091); }
    { list$str *l16 = &others_;
    int64_t b16 = 0, e16 = l16->len;
    for (int64_t c16 = b16; c16 < e16; c16++) {
    str *other_ = &l16->data[c16];
    {
    int64_t v17_0 = rt_add(({ str k = (*other_); int64_t o = INT64_C(0), *p = dict$str$i64$find(&(*dict$str$copies$Place_$at(&places_, (*name_), 1000093)).others_, k); p ? *p : o; }), times_, 1000093);
    *dict$str$i64$put(&(*dict$str$copies$Place_$at(&places_, (*name_), 1000093)).others_, (*other_)) = v17_0;
    }
    } }
    } }
    } }
    ret = dict$str$copies$Place_$take(&places_);
    goto done;
done:;
    dict$str$copies$Place_$drop(&places_);
    dict$str$i64$drop(&here_);
    copies$Place_$drop(&t8);
    list$str$drop(&t11);
    list$str$drop(&t12);
    list$str$drop(&others_);
    return ret;
}
static bool copies$only_working_copies_(list$copies$Document_ *restrict docs_, list$i64 *restrict group_, dict$str$str *restrict projects_) {
    rt_error err = {0};
    dict$str$bool seen_ = {0};
    bool ret = {0};
    {
    dict$str$bool v1_0 = ((dict$str$bool){0});
    dict$str$bool$set(&seen_, v1_0);
    }
    { list$i64 *l2 = &(*group_);
    int64_t b2 = 0, e2 = l2->len;
    for (int64_t c2 = b2; c2 < e2; c2++) {
    int64_t i_ = l2->data[c2];
    if (((dict$str$bool$find(&seen_, (*list$copies$Document_$at(&(*docs_), i_, 1000100)).place_) != NULL) || (!copies$on_purpose_(&(*list$copies$Document_$at(&(*docs_), (*list$i64$at(&(*group_), INT64_C(0), 1000100)), 1000100)).place_, &(*list$copies$Document_$at(&(*docs_), i_, 1000100)).place_, &(*projects_))))) {
    ret = false;
    goto done;
    } else {
    }
    {
    bool v3_0 = true;
    *dict$str$bool$put(&seen_, (*list$copies$Document_$at(&(*docs_), i_, 1000102)).place_) = v3_0;
    }
    } }
    ret = true;
    goto done;
done:;
    dict$str$bool$drop(&seen_);
    return ret;
}
static bool copies$on_purpose_(str *restrict a_, str *restrict b_, dict$str$str *restrict projects_) {
    rt_error err = {0};
    bool ret = {0};
    ret = ((str$eq((*a_), (*b_))) || ((dict$str$str$find(&(*projects_), (*a_)) != NULL) && (dict$str$str$find(&(*projects_), (*b_)) != NULL) && (str$eq((*dict$str$str$at(&(*projects_), (*a_), 1000107)), (*dict$str$str$at(&(*projects_), (*b_), 1000107))))));
    goto done;
done:;
    return ret;
}
static int tuple2$str$str$cmp(tuple2$str$str a, tuple2$str$str b) { int c; c = str$cmp(a.f0_, b.f0_); if (c) return c; c = str$cmp(a.f1_, b.f1_); if (c) return c; return 0; }
static void copies$show_copies_(str *restrict data_, str *restrict home_, list$str *restrict folders_, rt_error *raised) {
    rt_error err = {0};
    list$disk$File_ files_ = {0};
    list$disk$File_ t3 = {0};
    list$disk$File_ t5 = {0};
    list$str t7 = {0};
    list$str t8 = {0};
    dict$str$str projects_ = {0};
    list$copies$Document_ docs_ = {0};
    list$list$i64 groups_ = {0};
    int64_t failed_ = {0};
    dict$str$copies$Place_ places_ = {0};
    int64_t extra_ = {0};
    int64_t room_ = {0};
    list$tuple2$i64$str listed_ = {0};
    int64_t size_ = {0};
    list$str t22 = {0};
    list$str t23 = {0};
    str paths_ = {0};
    str t25 = {0};
    str t31 = {0};
    list$tuple2$i64$str t39 = {0};
    list$tuple2$i64$str t40 = {0};
    list$tuple2$i64$str order_ = {0};
    copies$Place_ *p_ = {0};
    str t46 = {0};
    list$tuple2$i64$str t49 = {0};
    list$tuple2$i64$str t50 = {0};
    list$tuple2$i64$str t51 = {0};
    int64_t shared_ = {0};
    str most_ = {0};
    str t55 = {0};
    list$tuple2$str$str t61 = {0};
    list$tuple2$str$str t62 = {0};
    list$tuple2$str$str working_ = {0};
    str t64 = {0};
    str t66 = {0};
    str t68 = {0};
    list$tuple2$i64$str t70 = {0};
    list$tuple2$i64$str t71 = {0};
    list$str t72 = {0};
    list$str t73 = {0};
    str t74 = {0};
    str t75 = {0};
    str t76 = {0};
    {
    list$disk$File_ v1_0 = ((list$disk$File_){0});
    list$disk$File_$set(&files_, v1_0);
    }
    { list$str *l2 = &(*folders_);
    int64_t b2 = 0, e2 = l2->len;
    for (int64_t c2 = b2; c2 < e2; c2++) {
    str *folder_ = &l2->data[c2];
    (void)(({ list$disk$File_ *l = &files_; list$disk$File_ *m = &(*list$disk$File_$set(&t3, ({ list$disk$File_ r = disk$scan_(&(*folder_), &err); if (UNLIKELY(err.kind)) goto failed; r; }))); list$disk$File_$extend(l, m->data, m->len); }));
    } }
    {
    list$disk$File_ v4_0 = ({ list$disk$File_$set(&t5, list$disk$File_$clone(&files_)); list$str$set(&t8, ({ list$str$drop(&t7);     { list$disk$File_ *l6 = &t5;     int64_t b6 = 0, e6 = l6->len;     for (int64_t c6 = b6; c6 < e6; c6++) {     disk$File_ *f_ = &l6->data[c6];     list$str$append(&t7, str$clone(&(*f_).path_));     } } list$str$take(&t7); })); list$disk$File_$arrange(&t5, str$order(t8.data, t8.len)); list$disk$File_$take(&t5); });
    list$disk$File_$set(&files_, v4_0);
    }
    {
    dict$str$str v9_0 = copies$git_projects_(&files_);
    dict$str$str$set(&projects_, v9_0);
    }
    {
    list$copies$Document_ v10_0 = copies$documents_(&files_, &projects_, &(*folders_));
    list$copies$Document_$set(&docs_, v10_0);
    }
    { tuple2$list$list$i64$i64 u11 = copies$same_(&docs_);
    list$list$i64$set(&groups_, u11.f0_);
    failed_ = u11.f1_;
    }
    {
    dict$str$copies$Place_ v12_0 = copies$count_(&docs_, &groups_, &projects_);
    dict$str$copies$Place_$set(&places_, v12_0);
    }
    {
    int64_t v13_0 = INT64_C(0);
    extra_ = v13_0;
    }
    {
    int64_t v14_0 = INT64_C(0);
    room_ = v14_0;
    }
    {
    list$tuple2$i64$str v15_0 = ((list$tuple2$i64$str){0});
    list$tuple2$i64$str$set(&listed_, v15_0);
    }
    { list$list$i64 *l16 = &groups_;
    int64_t b16 = 0, e16 = l16->len;
    for (int64_t c16 = b16; c16 < e16; c16++) {
    list$i64 *group_ = &l16->data[c16];
    if (((*group_).len < INT64_C(2))) {
    continue;
    } else {
    }
    {
    int64_t v17_0 = rt_mul((*list$copies$Document_$at(&docs_, (*list$i64$at(&(*group_), INT64_C(0), 1000124)), 1000124)).size_, rt_sub((*group_).len, INT64_C(1), 1000124), 1000124);
    size_ = v17_0;
    }
    { int64_t *p18 = &extra_;
    *p18 = rt_add((*p18), rt_sub((*group_).len, INT64_C(1), 1000125), 1000125); }
    { int64_t *p19 = &room_;
    *p19 = rt_add((*p19), size_, 1000126); }
    if (copies$only_working_copies_(&docs_, &(*group_), &projects_)) {
    continue;
    } else {
    }
    {
    str v20_0 = rt_join(s$0, (*list$str$set(&t23, ({ list$str$drop(&t22);     { list$i64 *l21 = &(*group_);     int64_t b21 = 0, e21 = l21->len;     for (int64_t c21 = b21; c21 < e21; c21++) {     int64_t i_ = l21->data[c21];     list$str$append(&t22, rt_concat(s$29, (*list$copies$Document_$at(&docs_, i_, 1000129)).path_));     } } list$str$take(&t22); }))));
    str$set(&paths_, v20_0);
    }
    (void)(list$tuple2$i64$str$append(&listed_, ((tuple2$i64$str){rt_sub(0, size_, 1000130), ({     int64_t v24 = (*group_).len;     str *v26 = &(*str$set(&t25, disk$size_text_((*list$copies$Document_$at(&docs_, (*list$i64$at(&(*group_), INT64_C(0), 1000130)), 1000130)).size_)));     str *v27 = &paths_; rt_text o = {0}, *out = &o; int64_t$show(out, v24); rt_put(out, s$71); rt_put(out, (*v26)); rt_put(out, s$72); rt_put(out, (*v27)); rt_put(out, s$0); rt_finish(out); })})));
    } }
    {
    int64_t v28 = docs_.len;
    int64_t v29 = groups_.len;
    int64_t v30 = extra_;
    str *v32 = &(*str$set(&t31, disk$size_text_(room_)));
    rt_text *out = &rt_out; out->len = 0;
    int64_t$show(out, v28);
    rt_put(out, s$73);
    int64_t$show(out, v29);
    rt_put(out, s$74);
    int64_t$show(out, v30);
    rt_put(out, s$75);
    rt_put(out, (*v32));
    rt_put(out, s$69);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    if ((failed_ > INT64_C(0))) {
    {
    int64_t v33 = failed_;
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$76);
    int64_t$show(out, v33);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } else {
    }
    if ((extra_ == INT64_C(0))) {
    goto done;
    } else {
    }
    {
    str *v34 = &s$77;
    str *v35 = &s$78;
    str *v36 = &s$79;
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$0);
    { int64_t from = out->len; rt_put(out, (*v34)); rt_pad(out, from, 10, true); }
    rt_put(out, s$1);
    { int64_t from = out->len; rt_put(out, (*v35)); rt_pad(out, from, 10, true); }
    rt_put(out, s$1);
    { int64_t from = out->len; rt_put(out, (*v36)); rt_pad(out, from, 10, true); }
    rt_put(out, s$28);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    {
    list$tuple2$i64$str v37_0 = ({ list$tuple2$i64$str$set(&t40, ({ list$tuple2$i64$str$drop(&t39);     { dict$str$copies$Place_ *l38 = &places_;     int64_t i38 = 0;     for (int64_t c38 = dict$str$copies$Place_$next(l38, 0); c38 < l38->used; c38 = dict$str$copies$Place_$next(l38, c38 + 1), i38++) {     str *name_ = &l38->entries[c38].key;     copies$Place_ *p_ = &l38->entries[c38].value;     if (!((rt_add((*p_).elsewhere_, (*p_).within_, 1000137) > INT64_C(0)))) continue;     list$tuple2$i64$str$append(&t39, ((tuple2$i64$str){rt_sub(0, rt_add((*p_).elsewhere_, (*p_).within_, 1000137), 1000137), str$clone(&(*name_))}));     } } list$tuple2$i64$str$take(&t39); })); list$tuple2$i64$str$arrange(&t40, tuple2$i64$str$order(t40.data, t40.len)); list$tuple2$i64$str$take(&t40); });
    list$tuple2$i64$str$set(&order_, v37_0);
    }
    { list$tuple2$i64$str *l41 = &order_;
    int64_t b41 = 0, e41 = rt_clamp(INT64_C(20), l41->len);
    for (int64_t c41 = b41; c41 < e41; c41++) {
    int64_t __ = l41->data[c41].f0_;
    str *name_ = &l41->data[c41].f1_;
    {
    copies$Place_ *v42_0 = &(*dict$str$copies$Place_$at(&places_, (*name_), 1000139));
    p_ = v42_0;
    }
    {
    int64_t v43 = (*p_).all_;
    int64_t v44 = (*p_).elsewhere_;
    int64_t v45 = (*p_).within_;
    str *v47 = &(*str$set(&t46, disk$short_(&(*name_), &(*home_))));
    rt_text *out = &rt_out; out->len = 0;
    { int64_t from = out->len; int64_t$show(out, v43); rt_pad(out, from, 10, true); }
    rt_put(out, s$1);
    { int64_t from = out->len; int64_t$show(out, v44); rt_pad(out, from, 10, true); }
    rt_put(out, s$1);
    { int64_t from = out->len; int64_t$show(out, v45); rt_pad(out, from, 10, true); }
    rt_put(out, s$29);
    rt_put(out, (*v47));
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    if (((*p_).elsewhere_ > INT64_C(0))) {
    { tuple2$i64$str u52 = tuple2$i64$str$clone(&(*list$tuple2$i64$str$at(&(*list$tuple2$i64$str$set(&t51, ({ list$tuple2$i64$str$set(&t50, ({ list$tuple2$i64$str$drop(&t49);     { dict$str$i64 *l48 = &(*p_).others_;     int64_t i48 = 0;     for (int64_t c48 = dict$str$i64$next(l48, 0); c48 < l48->used; c48 = dict$str$i64$next(l48, c48 + 1), i48++) {     str *other_ = &l48->entries[c48].key;     int64_t n_ = l48->entries[c48].value;     list$tuple2$i64$str$append(&t49, ((tuple2$i64$str){rt_sub(0, n_, 1000142), str$clone(&(*other_))}));     } } list$tuple2$i64$str$take(&t49); })); list$tuple2$i64$str$arrange(&t50, tuple2$i64$str$order(t50.data, t50.len)); list$tuple2$i64$str$take(&t50); }))), INT64_C(0), 1000142)));
    shared_ = u52.f0_;
    str$set(&most_, u52.f1_);
    }
    {
    str *v53 = &s$13;
    int64_t v54 = rt_sub(0, shared_, 1000143);
    str *v56 = &(*str$set(&t55, disk$short_(&most_, &(*home_))));
    rt_text *out = &rt_out; out->len = 0;
    { int64_t from = out->len; rt_put(out, (*v53)); rt_pad(out, from, 32, true); }
    rt_put(out, s$80);
    int64_t$show(out, v54);
    rt_put(out, s$81);
    rt_put(out, (*v56));
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } else {
    }
    } }
    if ((order_.len > INT64_C(20))) {
    {
    str *v57 = &s$13;
    int64_t v58 = rt_sub(order_.len, INT64_C(20), 1000145);
    rt_text *out = &rt_out; out->len = 0;
    { int64_t from = out->len; rt_put(out, (*v57)); rt_pad(out, from, 32, true); }
    rt_put(out, s$82);
    int64_t$show(out, v58);
    rt_put(out, s$83);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } else {
    }
    {
    list$tuple2$str$str v59_0 = ({ list$tuple2$str$str$set(&t62, ({ list$tuple2$str$str$drop(&t61);     { dict$str$str *l60 = &projects_;     int64_t i60 = 0;     for (int64_t c60 = dict$str$str$next(l60, 0); c60 < l60->used; c60 = dict$str$str$next(l60, c60 + 1), i60++) {     str *name_ = &l60->entries[c60].key;     str *project_ = &l60->entries[c60].value;     if (!(((!str$eq((*name_), (*project_))) && (dict$str$copies$Place_$find(&places_, (*name_)) != NULL) && (dict$str$copies$Place_$find(&places_, (*project_)) != NULL)))) continue;     list$tuple2$str$str$append(&t61, ((tuple2$str$str){str$clone(&(*project_)), str$clone(&(*name_))}));     } } list$tuple2$str$str$take(&t61); })); list$tuple2$str$str$arrange(&t62, tuple2$str$str$order(t62.data, t62.len)); list$tuple2$str$str$take(&t62); });
    list$tuple2$str$str$set(&working_, v59_0);
    }
    if ((working_.len > INT64_C(0))) {
    {
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$84);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } else {
    }
    { list$tuple2$str$str *l63 = &working_;
    int64_t b63 = 0, e63 = l63->len;
    for (int64_t c63 = b63; c63 < e63; c63++) {
    str *project_ = &l63->data[c63].f0_;
    str *name_ = &l63->data[c63].f1_;
    {
    str *v65 = &(*str$set(&t64, disk$short_(&(*name_), &(*home_))));
    str *v67 = &(*str$set(&t66, disk$short_(&(*project_), &(*home_))));
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$29);
    rt_put(out, (*v65));
    rt_put(out, s$85);
    rt_put(out, (*v67));
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } }
    if ((listed_.len > INT64_C(0))) {
    (void)(({ rt_write_file((*str$set(&t68, rt_concat((*data_), s$86))), (*str$set(&t74, rt_join(s$0, (*list$str$set(&t73, ({ list$str$drop(&t72);     { list$tuple2$i64$str *l69 = &(*list$tuple2$i64$str$set(&t71, ({ list$tuple2$i64$str$set(&t70, list$tuple2$i64$str$clone(&listed_)); list$tuple2$i64$str$arrange(&t70, tuple2$i64$str$order(t70.data, t70.len)); list$tuple2$i64$str$take(&t70); })));     int64_t b69 = 0, e69 = l69->len;     for (int64_t c69 = b69; c69 < e69; c69++) {     int64_t __ = l69->data[c69].f0_;     str *text_ = &l69->data[c69].f1_;     list$str$append(&t72, str$clone(&(*text_)));     } } list$str$take(&t72); })))))), &err); if (UNLIKELY(err.kind)) goto failed; }));
    {
    str *v77 = &(*str$set(&t76, disk$short_(&(*str$set(&t75, rt_concat((*data_), s$86))), &(*home_))));
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$87);
    rt_put(out, (*v77));
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } else {
    }
    goto done;
failed:; *raised = err;
done:;
    list$disk$File_$drop(&files_);
    list$disk$File_$drop(&t3);
    list$disk$File_$drop(&t5);
    list$str$drop(&t7);
    list$str$drop(&t8);
    dict$str$str$drop(&projects_);
    list$copies$Document_$drop(&docs_);
    list$list$i64$drop(&groups_);
    dict$str$copies$Place_$drop(&places_);
    list$tuple2$i64$str$drop(&listed_);
    list$str$drop(&t22);
    list$str$drop(&t23);
    str$drop(&paths_);
    str$drop(&t25);
    str$drop(&t31);
    list$tuple2$i64$str$drop(&t39);
    list$tuple2$i64$str$drop(&t40);
    list$tuple2$i64$str$drop(&order_);
    str$drop(&t46);
    list$tuple2$i64$str$drop(&t49);
    list$tuple2$i64$str$drop(&t50);
    list$tuple2$i64$str$drop(&t51);
    str$drop(&most_);
    str$drop(&t55);
    list$tuple2$str$str$drop(&t61);
    list$tuple2$str$str$drop(&t62);
    list$tuple2$str$str$drop(&working_);
    str$drop(&t64);
    str$drop(&t66);
    str$drop(&t68);
    list$tuple2$i64$str$drop(&t70);
    list$tuple2$i64$str$drop(&t71);
    list$str$drop(&t72);
    list$str$drop(&t73);
    str$drop(&t74);
    str$drop(&t75);
    str$drop(&t76);
}
static void copies$test_places_(rt_error *raised) {
    rt_error err = {0};
    dict$str$str t2 = {0};
    dict$str$str projects_ = {0};
    list$str t3 = {0};
    str t4 = {0};
    list$str t5 = {0};
    str t6 = {0};
    {
    dict$str$str v1_0 = ({ dict$str$str$drop(&t2); str$set(dict$str$str$put(&t2, s$61), str$clone(&s$61)); str$set(dict$str$str$put(&t2, s$88), str$clone(&s$61)); str$set(dict$str$str$put(&t2, s$89), str$clone(&s$89)); dict$str$str$take(&t2); });
    dict$str$str$set(&projects_, v1_0);
    }
    if (!(((str$eq((*str$set(&t4, copies$place_of_(&s$90, &projects_, &(*list$str$set(&t3, list$str$from((str[]){str$clone(&s$59)}, 1)))))), s$88)) && (str$eq((*str$set(&t6, copies$place_of_(&s$91, &projects_, &(*list$str$set(&t5, list$str$from((str[]){str$clone(&s$59)}, 1)))))), s$92))))) rt_stop(1000157, "%s", "assert failed: place_of(\042/h/P/w/x/y.md\042, projects, [\042/h/P\042]) == \042/h/P/w\042 and place_of(\042/h/P/s/t/u/v.md\042, projects, [\042/h/P\042]) == \042/h/P/s/t\042");
    if (!((copies$on_purpose_(&s$61, &s$88, &projects_) && (!copies$on_purpose_(&s$61, &s$89, &projects_)) && (!copies$on_purpose_(&s$93, &s$61, &projects_))))) rt_stop(1000158, "%s", "assert failed: on_purpose(\042/h/P/a\042, \042/h/P/w\042, projects) and not on_purpose(\042/h/P/a\042, \042/h/P/z\042, projects) and not on_purpose(\042/h/P/s\042, \042/h/P/a\042, projects)");
    goto done;
failed:; *raised = err;
done:;
    dict$str$str$drop(&t2);
    dict$str$str$drop(&projects_);
    list$str$drop(&t3);
    str$drop(&t4);
    list$str$drop(&t5);
    str$drop(&t6);
}
static void copies$test_only_working_copies_(rt_error *raised) {
    rt_error err = {0};
    dict$str$str t2 = {0};
    dict$str$str projects_ = {0};
    list$copies$Document_ docs_ = {0};
    list$i64 t4 = {0};
    list$i64 t5 = {0};
    list$i64 t6 = {0};
    list$i64 t7 = {0};
    {
    dict$str$str v1_0 = ({ dict$str$str$drop(&t2); str$set(dict$str$str$put(&t2, s$42), str$clone(&s$42)); str$set(dict$str$str$put(&t2, s$94), str$clone(&s$42)); dict$str$str$take(&t2); });
    dict$str$str$set(&projects_, v1_0);
    }
    {
    list$copies$Document_ v3_0 = list$copies$Document_$from((copies$Document_[]){((copies$Document_){.path_ = str$clone(&s$95), .size_ = INT64_C(4096), .place_ = str$clone(&s$42)}), ((copies$Document_){.path_ = str$clone(&s$96), .size_ = INT64_C(4096), .place_ = str$clone(&s$94)}), ((copies$Document_){.path_ = str$clone(&s$97), .size_ = INT64_C(4096), .place_ = str$clone(&s$42)}), ((copies$Document_){.path_ = str$clone(&s$98), .size_ = INT64_C(4096), .place_ = str$clone(&s$99)})}, 4);
    list$copies$Document_$set(&docs_, v3_0);
    }
    if (!(copies$only_working_copies_(&docs_, &(*list$i64$set(&t4, list$i64$from((int64_t[]){INT64_C(0), INT64_C(1)}, 2))), &projects_))) rt_stop(1000163, "%s", "assert failed: only_working_copies(docs, [0, 1], projects)");
    if (!(((!copies$only_working_copies_(&docs_, &(*list$i64$set(&t5, list$i64$from((int64_t[]){INT64_C(0), INT64_C(1), INT64_C(2)}, 3))), &projects_)) && (!copies$only_working_copies_(&docs_, &(*list$i64$set(&t6, list$i64$from((int64_t[]){INT64_C(0), INT64_C(1), INT64_C(3)}, 3))), &projects_)) && (!copies$only_working_copies_(&docs_, &(*list$i64$set(&t7, list$i64$from((int64_t[]){INT64_C(0), INT64_C(2)}, 2))), &projects_))))) rt_stop(1000164, "%s", "assert failed: not only_working_copies(docs, [0, 1, 2], projects) and not only_working_copies(docs, [0, 1, 3], projects) and not only_working_copies(docs, [0, 2], projects)");
    goto done;
failed:; *raised = err;
done:;
    dict$str$str$drop(&t2);
    dict$str$str$drop(&projects_);
    list$copies$Document_$drop(&docs_);
    list$i64$drop(&t4);
    list$i64$drop(&t5);
    list$i64$drop(&t6);
    list$i64$drop(&t7);
}
static void copies$test_count_(rt_error *raised) {
    rt_error err = {0};
    list$copies$Document_ docs_ = {0};
    dict$str$str t3 = {0};
    list$list$i64 t4 = {0};
    dict$str$str t5 = {0};
    dict$str$copies$Place_ places_ = {0};
    {
    list$copies$Document_ v1_0 = list$copies$Document_$from((copies$Document_[]){((copies$Document_){.path_ = str$clone(&s$95), .size_ = INT64_C(4096), .place_ = str$clone(&s$42)}), ((copies$Document_){.path_ = str$clone(&s$97), .size_ = INT64_C(4096), .place_ = str$clone(&s$42)}), ((copies$Document_){.path_ = str$clone(&s$98), .size_ = INT64_C(4096), .place_ = str$clone(&s$99)}), ((copies$Document_){.path_ = str$clone(&s$96), .size_ = INT64_C(4096), .place_ = str$clone(&s$94)})}, 4);
    list$copies$Document_$set(&docs_, v1_0);
    }
    {
    dict$str$copies$Place_ v2_0 = copies$count_(&docs_, &(*list$list$i64$set(&t4, list$list$i64$from((list$i64[]){list$i64$from((int64_t[]){INT64_C(0), INT64_C(1), INT64_C(2), INT64_C(3)}, 4)}, 1))), &(*dict$str$str$set(&t5, ({ dict$str$str$drop(&t3); str$set(dict$str$str$put(&t3, s$42), str$clone(&s$42)); str$set(dict$str$str$put(&t3, s$94), str$clone(&s$42)); dict$str$str$take(&t3); }))));
    dict$str$copies$Place_$set(&places_, v2_0);
    }
    if (!((((*dict$str$copies$Place_$at(&places_, s$42, 1000169)).all_ == INT64_C(2)) && ((*dict$str$copies$Place_$at(&places_, s$42, 1000169)).within_ == INT64_C(2)) && ((*dict$str$copies$Place_$at(&places_, s$42, 1000169)).elsewhere_ == INT64_C(2)) && ((*dict$str$copies$Place_$at(&places_, s$42, 1000169)).others_.len == INT64_C(1))))) rt_stop(1000169, "%s", "assert failed: places[\042/a\042].all == 2 and places[\042/a\042].within == 2 and places[\042/a\042].elsewhere == 2 and len(places[\042/a\042].others) == 1");
    if (!((((*dict$str$copies$Place_$at(&places_, s$99, 1000170)).within_ == INT64_C(0)) && ((*dict$str$i64$at(&(*dict$str$copies$Place_$at(&places_, s$99, 1000170)).others_, s$42, 1000170)) == INT64_C(1)) && ((*dict$str$i64$at(&(*dict$str$copies$Place_$at(&places_, s$99, 1000170)).others_, s$94, 1000170)) == INT64_C(1))))) rt_stop(1000170, "%s", "assert failed: places[\042/b\042].within == 0 and places[\042/b\042].others[\042/a\042] == 1 and places[\042/b\042].others[\042/w\042] == 1");
    goto done;
failed:; *raised = err;
done:;
    list$copies$Document_$drop(&docs_);
    dict$str$str$drop(&t3);
    list$list$i64$drop(&t4);
    dict$str$str$drop(&t5);
    dict$str$copies$Place_$drop(&places_);
}
static option$str seats$ai_(str *restrict program_) {
    rt_error err = {0};
    dict$str$str t2 = {0};
    dict$str$str names_ = {0};
    str t3 = {0};
    option$str t4 = {0};
    option$str ret = {0};
    {
    dict$str$str v1_0 = ({ dict$str$str$drop(&t2); str$set(dict$str$str$put(&t2, s$100), str$clone(&s$101)); str$set(dict$str$str$put(&t2, s$102), str$clone(&s$103)); str$set(dict$str$str$put(&t2, s$104), str$clone(&s$105)); str$set(dict$str$str$put(&t2, s$106), str$clone(&s$107)); str$set(dict$str$str$put(&t2, s$108), str$clone(&s$109)); str$set(dict$str$str$put(&t2, s$110), str$clone(&s$111)); str$set(dict$str$str$put(&t2, s$112), str$clone(&s$113)); dict$str$str$take(&t2); });
    dict$str$str$set(&names_, v1_0);
    }
    ret = option$str$clone(&(*({ str *p = dict$str$str$find(&names_, (*str$set(&t3, rt_lower((*program_), rt_lower_map, 1434)))); t4 = p ? (option$str){true, *p} : (option$str){0}; &t4; })));
    goto done;
done:;
    dict$str$str$drop(&t2);
    dict$str$str$drop(&names_);
    str$drop(&t3);
    return ret;
}
static list$seats$Use_ seats$read_uses_(str *restrict text_) {
    rt_error err = {0};
    list$seats$Use_ uses_ = {0};
    str program_ = {0};
    str kind_ = {0};
    int64_t process_ = {0};
    str t6 = {0};
    str value_ = {0};
    ValueError_ t10 = {0};
    list$seats$Use_ ret = {0};
    {
    list$seats$Use_ v1_0 = ((list$seats$Use_){0});
    list$seats$Use_$set(&uses_, v1_0);
    }
    {
    str v2_0 = str$clone(&s$13);
    str$set(&program_, v2_0);
    }
    {
    str v3_0 = str$clone(&s$13);
    str$set(&kind_, v3_0);
    }
    {
    int64_t v4_0 = INT64_C(0);
    process_ = v4_0;
    }
    { rt_cut l5 = rt_start((*str$set(&t6, str$clone(&(*text_)))), RT_SPACE, -1, 3000031); str s5;
    for (int64_t i5 = 0; rt_next_line(&l5, &s5); i5++) {
    str *line_ = &s5;
    {
    str v7_0 = str$slice((*line_), INT64_C(1), INT64_MAX);
    str$set(&value_, v7_0);
    }
    if (rt_startswith((*line_), s$114)) {
    {
    int64_t v9_0 = ({ int64_t r = rt_read_whole(value_, 10, 9223372036854775807u, 9223372036854775808u, "i64", &err); if (UNLIKELY(err.kind)) goto caught8; r; });
    process_ = v9_0;
    }
    goto end8;
    caught8:; 
    if (err.kind == 1) { ValueError_ *e = err.value; ValueError_$set(&t10, *e); free(e); err = (rt_error){0};
    {
    int64_t v11_0 = INT64_C(0);
    process_ = v11_0;
    }
    goto end8; }
    end8:;
    } else {
    if (rt_startswith((*line_), s$115)) {
    {
    str v12_0 = rt_compact(value_);
    str$set(&program_, v12_0);
    }
    } else {
    if (rt_startswith((*line_), s$116)) {
    {
    str v13_0 = rt_compact(value_);
    str$set(&kind_, v13_0);
    }
    } else {
    if (rt_startswith((*line_), s$117)) {
    (void)(list$seats$Use_$append(&uses_, ((seats$Use_){.program_ = str$clone(&program_), .process_ = process_, .kind_ = str$clone(&kind_), .path_ = rt_compact(value_)})));
    } else {
    }
    }
    }
    }
    } }
    ret = list$seats$Use_$take(&uses_);
    goto done;
done:;
    list$seats$Use_$drop(&uses_);
    str$drop(&program_);
    str$drop(&kind_);
    str$drop(&t6);
    str$drop(&value_);
    ValueError_$drop(&t10);
    return ret;
}
static list$seats$Seat_ seats$read_seats_(str *restrict data_, rt_error *raised) {
    rt_error err = {0};
    list$seats$Seat_ seats_ = {0};
    str t3 = {0};
    list$disk$File_ t4 = {0};
    str t6 = {0};
    list$str lines_ = {0};
    list$str t7 = {0};
    list$str t8 = {0};
    str t9 = {0};
    str t11 = {0};
    str t12 = {0};
    list$seats$Seat_ ret = {0};
    {
    list$seats$Seat_ v1_0 = ((list$seats$Seat_){0});
    list$seats$Seat_$set(&seats_, v1_0);
    }
    { list$disk$File_ *l2 = &(*list$disk$File_$set(&t4, ({ list$disk$File_ r = disk$scan_(&(*str$set(&t3, rt_concat((*data_), s$118))), &err); if (UNLIKELY(err.kind)) goto failed; r; })));
    int64_t b2 = 0, e2 = l2->len;
    for (int64_t c2 = b2; c2 < e2; c2++) {
    disk$File_ *f_ = &l2->data[c2];
    {
    list$str v5_0 = rt_splitlines((*str$set(&t6, ({ str r = rt_read_file((*f_).path_, true, &err); if (UNLIKELY(err.kind)) goto failed; r; }))));
    list$str$set(&lines_, v5_0);
    }
    if ((lines_.len >= INT64_C(3))) {
    (void)(list$seats$Seat_$append(&seats_, ({ str$set(&t9, str$clone(&(*list$str$end(&(*list$str$set(&t7, rt_split((*f_).path_, s$2, -1, 3000051))), INT64_C(1), 3000051)))); __auto_type x10 = ({ int64_t r = rt_read_whole((*list$str$at(&lines_, INT64_C(0), 3000051)), 10, 9223372036854775807u, 9223372036854775808u, "i64", &err); if (UNLIKELY(err.kind)) goto failed; r; }); str$set(&t11, str$clone(&(*list$str$at(&lines_, INT64_C(1), 3000051)))); str$set(&t12, rt_join(s$1, (*({ t8 = list$str$slice(&lines_, INT64_C(2), INT64_MAX); &t8; })))); ((seats$Seat_){.name_ = str$take(&t9), .time_ = x10, .folder_ = str$take(&t11), .note_ = str$take(&t12)}); })));
    } else {
    }
    } }
    ret = list$seats$Seat_$take(&seats_);
    goto done;
    goto done;
failed:; *raised = err;
done:;
    list$seats$Seat_$drop(&seats_);
    str$drop(&t3);
    list$disk$File_$drop(&t4);
    str$drop(&t6);
    list$str$drop(&lines_);
    list$str$drop(&t7);
    str$drop(&t9);
    str$drop(&t11);
    str$drop(&t12);
    return ret;
}
static void seats$sit_(str *restrict data_, str *restrict name_, str *restrict folder_, str *restrict note_, rt_error *raised) {
    rt_error err = {0};
    list$seats$Seat_ t2 = {0};
    str t5 = {0};
    str t8 = {0};
    str t12 = {0};
    if (((str$eq((*name_), s$13)) || ({ str x = s$2; rt_find((*name_), x) != NULL; }) || rt_startswith((*name_), s$69))) {
    rt_exit(s$119);
    } else {
    }
    if ((str$eq((*note_), s$13))) {
    rt_exit(s$120);
    } else {
    }
    { list$seats$Seat_ *l1 = &(*list$seats$Seat_$set(&t2, ({ list$seats$Seat_ r = seats$read_seats_(&(*data_), &err); if (UNLIKELY(err.kind)) goto failed; r; })));
    int64_t b1 = 0, e1 = l1->len;
    for (int64_t c1 = b1; c1 < e1; c1++) {
    seats$Seat_ *seat_ = &l1->data[c1];
    if (((str$eq((*seat_).name_, (*name_))) && (!str$eq((*seat_).folder_, (*folder_))))) {
    rt_exit((*str$set(&t5, ({     str *v3 = &(*name_);     str *v4 = &(*seat_).folder_; rt_text o = {0}, *out = &o; rt_put(out, (*v3)); rt_put(out, s$121); rt_put(out, (*v4)); rt_put(out, s$122); rt_finish(out); }))));
    } else {
    }
    } }
    (void)(({ rt_write_file((*str$set(&t8, ({     str *v6 = &(*data_);     str *v7 = &(*name_); rt_text o = {0}, *out = &o; rt_put(out, (*v6)); rt_put(out, s$123); rt_put(out, (*v7)); rt_finish(out); }))), (*str$set(&t12, ({     int64_t v9 = disk$now_();     str *v10 = &(*folder_);     str *v11 = &(*note_); rt_text o = {0}, *out = &o; int64_t$show(out, v9); rt_put(out, s$0); rt_put(out, (*v10)); rt_put(out, s$0); rt_put(out, (*v11)); rt_put(out, s$0); rt_finish(out); }))), &err); if (UNLIKELY(err.kind)) goto failed; }));
    goto done;
failed:; *raised = err;
done:;
    list$seats$Seat_$drop(&t2);
    str$drop(&t5);
    str$drop(&t8);
    str$drop(&t12);
}
static void seats$leave_(str *restrict data_, str *restrict name_, rt_error *raised) {
    rt_error err = {0};
    list$seats$Seat_ t2 = {0};
    str t5 = {0};
    str t7 = {0};
    { list$seats$Seat_ *l1 = &(*list$seats$Seat_$set(&t2, ({ list$seats$Seat_ r = seats$read_seats_(&(*data_), &err); if (UNLIKELY(err.kind)) goto failed; r; })));
    int64_t b1 = 0, e1 = l1->len;
    for (int64_t c1 = b1; c1 < e1; c1++) {
    seats$Seat_ *seat_ = &l1->data[c1];
    if ((str$eq((*seat_).name_, (*name_)))) {
    (void)(({ rt_write_file((*str$set(&t5, ({     str *v3 = &(*data_);     str *v4 = &(*name_); rt_text o = {0}, *out = &o; rt_put(out, (*v3)); rt_put(out, s$123); rt_put(out, (*v4)); rt_finish(out); }))), s$13, &err); if (UNLIKELY(err.kind)) goto failed; }));
    goto done;
    } else {
    }
    } }
    rt_exit((*str$set(&t7, ({     str *v6 = &(*name_); rt_text o = {0}, *out = &o; rt_put(out, s$124); rt_put(out, (*v6)); rt_put(out, s$125); rt_finish(out); }))));
    goto done;
failed:; *raised = err;
done:;
    list$seats$Seat_$drop(&t2);
    str$drop(&t5);
    str$drop(&t7);
}
static str seats$seat_text_(seats$Seat_ *restrict seat_, str *restrict home_) {
    rt_error err = {0};
    int64_t age_ = {0};
    str old_ = {0};
    str t4 = {0};
    str t8 = {0};
    str ret = {0};
    {
    int64_t v1_0 = rt_sub(disk$now_(), (*seat_).time_, 3000072);
    age_ = v1_0;
    }
    {
    str v2_0 = str$clone(&(*((age_ > rt_mul(INT64_C(12), INT64_C(3600), 3000073)) ? &s$126 : &s$13)));
    str$set(&old_, v2_0);
    }
    ret = ({     str *v3 = &(*seat_).name_;     str *v5 = &(*str$set(&t4, disk$short_(&(*seat_).folder_, &(*home_))));     str *v6 = &s$13;     str *v7 = &(*seat_).note_;     str *v9 = &(*str$set(&t8, disk$ago_(age_)));     str *v10 = &old_; rt_text o = {0}, *out = &o; { int64_t from = out->len; rt_put(out, (*v3)); rt_pad(out, from, 20, false); } rt_put(out, s$1); rt_put(out, (*v5)); rt_put(out, s$0); { int64_t from = out->len; rt_put(out, (*v6)); rt_pad(out, from, 22, true); } rt_put(out, s$1); rt_put(out, (*v7)); rt_put(out, s$127); rt_put(out, (*v9)); rt_put(out, s$128); rt_put(out, (*v10)); rt_finish(out); });
    goto done;
done:;
    str$drop(&old_);
    str$drop(&t4);
    str$drop(&t8);
    return ret;
}
static list$tuple2$str$i64 seats$programs_(list$seats$Use_ *restrict uses_) {
    rt_error err = {0};
    dict$tuple2$str$i64$bool seen_ = {0};
    dict$str$i64 counts_ = {0};
    tuple2$str$i64 t4 = {0};
    tuple2$str$i64 t5 = {0};
    list$tuple2$i64$str t10 = {0};
    list$tuple2$i64$str t11 = {0};
    list$tuple2$i64$str t13 = {0};
    list$tuple2$str$i64 t14 = {0};
    list$tuple2$str$i64 ret = {0};
    {
    dict$tuple2$str$i64$bool v1_0 = ((dict$tuple2$str$i64$bool){0});
    dict$tuple2$str$i64$bool$set(&seen_, v1_0);
    }
    {
    dict$str$i64 v2_0 = ((dict$str$i64){0});
    dict$str$i64$set(&counts_, v2_0);
    }
    { list$seats$Use_ *l3 = &(*uses_);
    int64_t b3 = 0, e3 = l3->len;
    for (int64_t c3 = b3; c3 < e3; c3++) {
    seats$Use_ *use_ = &l3->data[c3];
    if ((!(dict$tuple2$str$i64$bool$find(&seen_, (*tuple2$str$i64$set(&t4, ((tuple2$str$i64){str$clone(&(*use_).program_), (*use_).process_})))) != NULL))) {
    {
    bool v6_0 = true;
    *dict$tuple2$str$i64$bool$put(&seen_, (*tuple2$str$i64$set(&t5, ((tuple2$str$i64){str$clone(&(*use_).program_), (*use_).process_})))) = v6_0;
    }
    {
    int64_t v7_0 = rt_add(({ str k = (*use_).program_; int64_t o = INT64_C(0), *p = dict$str$i64$find(&counts_, k); p ? *p : o; }), INT64_C(1), 3000083);
    *dict$str$i64$put(&counts_, (*use_).program_) = v7_0;
    }
    } else {
    }
    } }
    ret = ({ list$tuple2$str$i64$drop(&t14);     { list$tuple2$i64$str *l8 = &(*list$tuple2$i64$str$set(&t13, ({ list$tuple2$i64$str$set(&t11, ({ list$tuple2$i64$str$drop(&t10);     { dict$str$i64 *l12 = &counts_;     int64_t i12 = 0;     for (int64_t c12 = dict$str$i64$next(l12, 0); c12 < l12->used; c12 = dict$str$i64$next(l12, c12 + 1), i12++) {     str *name_ = &l12->entries[c12].key;     int64_t count_ = l12->entries[c12].value;     list$tuple2$i64$str$append(&t10, ((tuple2$i64$str){rt_sub(0, count_, 3000084), str$clone(&(*name_))}));     } } list$tuple2$i64$str$take(&t10); })); list$tuple2$i64$str$arrange(&t11, tuple2$i64$str$order(t11.data, t11.len)); list$tuple2$i64$str$take(&t11); })));     int64_t b8 = 0, e8 = l8->len;     for (int64_t c8 = b8; c8 < e8; c8++) {     int64_t count_ = l8->data[c8].f0_;     str *name_ = &l8->data[c8].f1_;     list$tuple2$str$i64$append(&t14, ((tuple2$str$i64){str$clone(&(*name_)), rt_sub(0, count_, 3000084)}));     } } list$tuple2$str$i64$take(&t14); });
    goto done;
done:;
    dict$tuple2$str$i64$bool$drop(&seen_);
    dict$str$i64$drop(&counts_);
    tuple2$str$i64$drop(&t4);
    tuple2$str$i64$drop(&t5);
    list$tuple2$i64$str$drop(&t10);
    list$tuple2$i64$str$drop(&t11);
    list$tuple2$i64$str$drop(&t13);
    list$tuple2$str$i64$drop(&t14);
    return ret;
}
static int tuple2$tuple2$str$str$i64$cmp(tuple2$tuple2$str$str$i64 a, tuple2$tuple2$str$str$i64 b) { int c; c = tuple2$str$str$cmp(a.f0_, b.f0_); if (c) return c; c = int64_t$cmp(a.f1_, b.f1_); if (c) return c; return 0; }
static void seats$show_who_(str *restrict data_, str *restrict home_, list$seats$Use_ *restrict uses_, rt_error *raised) {
    rt_error err = {0};
    dict$tuple2$str$str$i64 places_ = {0};
    option$str name_ = {0};
    tuple2$str$str key_ = {0};
    list$tuple2$tuple2$str$str$i64 t8 = {0};
    list$tuple2$tuple2$str$str$i64 t9 = {0};
    list$tuple2$tuple2$str$str$i64 t11 = {0};
    str where_ = {0};
    list$seats$Seat_ seats_ = {0};
    str t19 = {0};
    {
    dict$tuple2$str$str$i64 v1_0 = ((dict$tuple2$str$str$i64){0});
    dict$tuple2$str$str$i64$set(&places_, v1_0);
    }
    { list$seats$Use_ *l2 = &(*uses_);
    int64_t b2 = 0, e2 = l2->len;
    for (int64_t c2 = b2; c2 < e2; c2++) {
    seats$Use_ *use_ = &l2->data[c2];
    {
    option$str v3_0 = seats$ai_(&(*use_).program_);
    option$str$set(&name_, v3_0);
    }
    if (((str$eq((*use_).kind_, s$129)) && (!(!name_.some)))) {
    {
    tuple2$str$str v4_0 = ((tuple2$str$str){str$clone(&name_.v), str$clone(&(*use_).path_)});
    tuple2$str$str$set(&key_, v4_0);
    }
    {
    int64_t v5_0 = rt_add(({ tuple2$str$str k = key_; int64_t o = INT64_C(0), *p = dict$tuple2$str$str$i64$find(&places_, k); p ? *p : o; }), INT64_C(1), 3000092);
    *dict$tuple2$str$str$i64$put(&places_, key_) = v5_0;
    }
    } else {
    }
    } }
    {
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$130);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    { list$tuple2$tuple2$str$str$i64 *l6 = &(*list$tuple2$tuple2$str$str$i64$set(&t11, ({ list$tuple2$tuple2$str$str$i64$set(&t9, ({ list$tuple2$tuple2$str$str$i64$drop(&t8);     { dict$tuple2$str$str$i64 *l10 = &places_;     int64_t i10 = 0;     for (int64_t c10 = dict$tuple2$str$str$i64$next(l10, 0); c10 < l10->used; c10 = dict$tuple2$str$str$i64$next(l10, c10 + 1), i10++) {     tuple2$str$str *key_ = &l10->entries[c10].key;     int64_t count_ = l10->entries[c10].value;     list$tuple2$tuple2$str$str$i64$append(&t8, ((tuple2$tuple2$str$str$i64){tuple2$str$str$clone(&(*key_)), count_}));     } } list$tuple2$tuple2$str$str$i64$take(&t8); })); list$tuple2$tuple2$str$str$i64$arrange(&t9, tuple2$tuple2$str$str$i64$order(t9.data, t9.len)); list$tuple2$tuple2$str$str$i64$take(&t9); })));
    int64_t b6 = 0, e6 = l6->len;
    for (int64_t c6 = b6; c6 < e6; c6++) {
    str *name_ = &l6->data[c6].f0_.f0_;
    str *path_ = &l6->data[c6].f0_.f1_;
    int64_t count_ = l6->data[c6].f1_;
    {
    str v12_0 = ((str$eq((*path_), s$2)) ? str$clone(&s$131) : disk$short_(&(*path_), &(*home_)));
    str$set(&where_, v12_0);
    }
    {
    str *v13 = &(*name_);
    int64_t v14 = count_;
    str *v15 = &(*((count_ == INT64_C(1)) ? &s$132 : &s$133));
    str *v16 = &where_;
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$29);
    { int64_t from = out->len; rt_put(out, (*v13)); rt_pad(out, from, 14, false); }
    rt_put(out, s$1);
    { int64_t from = out->len; int64_t$show(out, v14); rt_pad(out, from, 3, true); }
    rt_put(out, s$1);
    rt_put(out, (*v15));
    rt_put(out, s$29);
    rt_put(out, (*v16));
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } }
    if ((places_.len == INT64_C(0))) {
    {
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$23);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } else {
    }
    {
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$134);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    {
    list$seats$Seat_ v17_0 = ({ list$seats$Seat_ r = seats$read_seats_(&(*data_), &err); if (UNLIKELY(err.kind)) goto failed; r; });
    list$seats$Seat_$set(&seats_, v17_0);
    }
    { list$seats$Seat_ *l18 = &seats_;
    int64_t b18 = 0, e18 = l18->len;
    for (int64_t c18 = b18; c18 < e18; c18++) {
    seats$Seat_ *seat_ = &l18->data[c18];
    {
    str *v20 = &(*str$set(&t19, seats$seat_text_(&(*seat_), &(*home_))));
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$29);
    rt_put(out, (*v20));
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } }
    if ((seats_.len == INT64_C(0))) {
    {
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$135);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } else {
    }
    goto done;
failed:; *raised = err;
done:;
    dict$tuple2$str$str$i64$drop(&places_);
    option$str$drop(&name_);
    tuple2$str$str$drop(&key_);
    list$tuple2$tuple2$str$str$i64$drop(&t8);
    list$tuple2$tuple2$str$str$i64$drop(&t9);
    list$tuple2$tuple2$str$str$i64$drop(&t11);
    str$drop(&where_);
    list$seats$Seat_$drop(&seats_);
    str$drop(&t19);
}
static bool seats$show_check_(str *restrict data_, str *restrict home_, str *restrict path_, bool changed_, list$seats$Use_ *restrict uses_, rt_error *raised) {
    rt_error err = {0};
    bool busy_ = {0};
    list$disk$File_ files_ = {0};
    int64_t size_ = {0};
    int64_t fresh_ = {0};
    int64_t closed_ = {0};
    int64_t count_ = {0};
    str t12 = {0};
    str t16 = {0};
    IoError_ t22 = {0};
    str t23 = {0};
    list$seats$Use_ t28 = {0};
    list$seats$Use_ within_ = {0};
    list$tuple2$str$i64 t30 = {0};
    list$str t34 = {0};
    list$str t35 = {0};
    str example_ = {0};
    str t39 = {0};
    list$seats$Seat_ t42 = {0};
    str t44 = {0};
    bool ret = {0};
    {
    bool v1_0 = false;
    busy_ = v1_0;
    }
    {
    list$disk$File_ v3_0 = ({ list$disk$File_ r = disk$scan_(&(*path_), &err); if (UNLIKELY(err.kind)) goto caught2; r; });
    list$disk$File_$set(&files_, v3_0);
    }
    {
    int64_t v4_0 = INT64_C(0);
    size_ = v4_0;
    }
    {
    int64_t v5_0 = INT64_C(0);
    fresh_ = v5_0;
    }
    {
    int64_t v6_0 = INT64_C(0);
    closed_ = v6_0;
    }
    { list$disk$File_ *l7 = &files_;
    int64_t b7 = 0, e7 = l7->len;
    for (int64_t c7 = b7; c7 < e7; c7++) {
    disk$File_ *f_ = &l7->data[c7];
    if (((*f_).size_ < INT64_C(0))) {
    { int64_t *p8 = &closed_;
    *p8 = rt_add((*p8), INT64_C(1), 3000116); }
    } else {
    { int64_t *p9 = &size_;
    *p9 = rt_add((*p9), (*f_).size_, 3000118); }
    { int64_t *p10 = &fresh_;
    *p10 = rt_add((*p10), (((*f_).time_ > rt_sub(disk$now_(), INT64_C(3600), 3000119)) ? INT64_C(1) : INT64_C(0)), 3000119); }
    }
    } }
    {
    int64_t v11_0 = rt_sub(files_.len, closed_, 3000120);
    count_ = v11_0;
    }
    {
    str *v13 = &(*str$set(&t12, disk$short_(&(*path_), &(*home_))));
    int64_t v14 = count_;
    str *v15 = &(*((count_ == INT64_C(1)) ? &s$13 : &s$137));
    str *v17 = &(*str$set(&t16, disk$size_text_(size_)));
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, (*v13));
    rt_put(out, s$8);
    int64_t$show(out, v14);
    rt_put(out, s$136);
    rt_put(out, (*v15));
    rt_put(out, s$127);
    rt_put(out, (*v17));
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    if ((fresh_ > INT64_C(0))) {
    {
    bool v18_0 = true;
    busy_ = v18_0;
    }
    {
    int64_t v19 = fresh_;
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$138);
    int64_t$show(out, v19);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } else {
    }
    if ((closed_ > INT64_C(0))) {
    {
    bool v20_0 = true;
    busy_ = v20_0;
    }
    {
    int64_t v21 = closed_;
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$139);
    int64_t$show(out, v21);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } else {
    }
    goto end2;
    caught2:; 
    if (err.kind == 2) { IoError_ *e = err.value; IoError_$set(&t22, *e); free(e); err = (rt_error){0};
    {
    str *v24 = &(*str$set(&t23, disk$short_(&(*path_), &(*home_))));
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, (*v24));
    rt_put(out, s$140);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    if (changed_) {
    {
    bool v25_0 = true;
    busy_ = v25_0;
    }
    {
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$141);
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } else {
    }
    goto end2; }
    goto failed;
    end2:;
    {
    list$seats$Use_ v26_0 = ({ list$seats$Use_$drop(&t28);     { list$seats$Use_ *l27 = &(*uses_);     int64_t b27 = 0, e27 = l27->len;     for (int64_t c27 = b27; c27 < e27; c27++) {     seats$Use_ *use_ = &l27->data[c27];     if (!(disk$inside_(&(*use_).path_, &(*path_)))) continue;     list$seats$Use_$append(&t28, seats$Use_$clone(&(*use_)));     } } list$seats$Use_$take(&t28); });
    list$seats$Use_$set(&within_, v26_0);
    }
    { list$tuple2$str$i64 *l29 = &(*list$tuple2$str$i64$set(&t30, seats$programs_(&within_)));
    int64_t b29 = 0, e29 = l29->len;
    for (int64_t c29 = b29; c29 < e29; c29++) {
    str *name_ = &l29->data[c29].f0_;
    int64_t count_ = l29->data[c29].f1_;
    {
    bool v31_0 = true;
    busy_ = v31_0;
    }
    {
    str v32_0 = str$clone(&(*list$str$at(&(*list$str$set(&t35, ({ list$str$drop(&t34);     { list$seats$Use_ *l33 = &within_;     int64_t b33 = 0, e33 = l33->len;     for (int64_t c33 = b33; c33 < e33; c33++) {     seats$Use_ *use_ = &l33->data[c33];     if (!((str$eq((*use_).program_, (*name_))))) continue;     list$str$append(&t34, str$clone(&(*use_).path_));     } } list$str$take(&t34); }))), INT64_C(0), 3000136)));
    str$set(&example_, v32_0);
    }
    {
    str *v36 = &(*name_);
    int64_t v37 = count_;
    str *v38 = &(*((count_ == INT64_C(1)) ? &s$143 : &s$133));
    str *v40 = &(*str$set(&t39, disk$short_(&example_, &(*home_))));
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$29);
    rt_put(out, (*v36));
    rt_put(out, s$142);
    int64_t$show(out, v37);
    rt_put(out, s$1);
    rt_put(out, (*v38));
    rt_put(out, s$144);
    rt_put(out, (*v40));
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } }
    { list$seats$Seat_ *l41 = &(*list$seats$Seat_$set(&t42, ({ list$seats$Seat_ r = seats$read_seats_(&(*data_), &err); if (UNLIKELY(err.kind)) goto failed; r; })));
    int64_t b41 = 0, e41 = l41->len;
    for (int64_t c41 = b41; c41 < e41; c41++) {
    seats$Seat_ *seat_ = &l41->data[c41];
    if ((disk$inside_(&(*seat_).folder_, &(*path_)) || disk$inside_(&(*path_), &(*seat_).folder_))) {
    {
    bool v43_0 = true;
    busy_ = v43_0;
    }
    {
    str *v45 = &(*str$set(&t44, seats$seat_text_(&(*seat_), &(*home_))));
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, s$145);
    rt_put(out, (*v45));
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    } else {
    }
    } }
    {
    str *v46 = &(*(busy_ ? &s$146 : &s$147));
    rt_text *out = &rt_out; out->len = 0;
    rt_put(out, (*v46));
    rt_put_c(out, "\n"); rt_print(out, stdout); }
    ret = busy_;
    goto done;
    goto done;
failed:; *raised = err;
done:;
    list$disk$File_$drop(&files_);
    str$drop(&t12);
    str$drop(&t16);
    IoError_$drop(&t22);
    str$drop(&t23);
    list$seats$Use_$drop(&t28);
    list$seats$Use_$drop(&within_);
    list$tuple2$str$i64$drop(&t30);
    list$str$drop(&t34);
    list$str$drop(&t35);
    str$drop(&example_);
    str$drop(&t39);
    list$seats$Seat_$drop(&t42);
    str$drop(&t44);
    return ret;
}
static bool seats$Use_$eq(seats$Use_ a, seats$Use_ b) { return str$eq(a.program_, b.program_) && int64_t$eq(a.process_, b.process_) && str$eq(a.kind_, b.kind_) && str$eq(a.path_, b.path_); }
static bool tuple2$str$i64$eq(tuple2$str$i64 a, tuple2$str$i64 b) { return str$eq(a.f0_, b.f0_) && int64_t$eq(a.f1_, b.f1_); }
static bool list$tuple2$str$i64$eq(list$tuple2$str$i64 a, list$tuple2$str$i64 b) { if (a.len != b.len) return false; for (int64_t i = 0; i < a.len; i++) if (!tuple2$str$i64$eq(a.data[i], b.data[i])) return false; return true; }
static void seats$test_uses_(rt_error *raised) {
    rt_error err = {0};
    list$seats$Use_ uses_ = {0};
    seats$Use_ t2 = {0};
    list$tuple2$str$i64 t3 = {0};
    list$tuple2$str$i64 t4 = {0};
    {
    list$seats$Use_ v1_0 = seats$read_uses_(&s$148);
    list$seats$Use_$set(&uses_, v1_0);
    }
    if (!(((uses_.len == INT64_C(4)) && (seats$Use_$eq((*list$seats$Use_$at(&uses_, INT64_C(1), 3000147)), (*seats$Use_$set(&t2, ((seats$Use_){.program_ = str$clone(&s$100), .process_ = INT64_C(12), .kind_ = str$clone(&s$149), .path_ = str$clone(&s$150)}))))) && ((*list$seats$Use_$at(&uses_, INT64_C(3), 3000147)).process_ == INT64_C(9))))) rt_stop(3000147, "%s", "assert failed: len(uses) == 4 and uses[1] == Use(\042claude\042, 12, \0423\042, \042/h/P/a b.txt\042) and uses[3].process == 9");
    if (!((list$tuple2$str$i64$eq((*list$tuple2$str$i64$set(&t3, seats$programs_(&uses_))), (*list$tuple2$str$i64$set(&t4, list$tuple2$str$i64$from((tuple2$str$i64[]){((tuple2$str$i64){str$clone(&s$100), INT64_C(2)}), ((tuple2$str$i64){str$clone(&s$151), INT64_C(1)})}, 2))))))) rt_stop(3000148, "%s", "assert failed: programs(uses) == [(\042claude\042, 2), (\042vim\042, 1)]");
    goto done;
failed:; *raised = err;
done:;
    list$seats$Use_$drop(&uses_);
    seats$Use_$drop(&t2);
    list$tuple2$str$i64$drop(&t3);
    list$tuple2$str$i64$drop(&t4);
}
static int64_t def$run_(list$str *restrict args_, rt_error *raised) {
    rt_error err = {0};
    str t2 = {0};
    str t3 = {0};
    str t4 = {0};
    str home_ = {0};
    str data_ = {0};
    str command_ = {0};
    str t7 = {0};
    str t8 = {0};
    list$str t9 = {0};
    list$str folders_ = {0};
    list$str t10 = {0};
    list$str t11 = {0};
    str t12 = {0};
    list$str t13 = {0};
    str t14 = {0};
    str t15 = {0};
    list$seats$Use_ t16 = {0};
    str t17 = {0};
    list$seats$Use_ t18 = {0};
    int64_t ret = {0};
    {
    str$set(&t2, str$clone(&(*list$str$at(&(*args_), INT64_C(1), 5))));
    str$set(&t3, str$clone(&(*list$str$at(&(*args_), INT64_C(2), 5))));
    str$set(&t4, str$clone(&(*list$str$at(&(*args_), INT64_C(3), 5))));
    str$set(&home_, str$take(&t2));
    str$set(&data_, str$take(&t3));
    str$set(&command_, str$take(&t4));
    }
    if (((str$eq(command_, s$152)) || (str$eq(command_, s$153)))) {
    {
    list$str v5_0 = ({ list$str$drop(&t9);     { rt_cut l6 = rt_start((*str$set(&t8, ({ str r = rt_read_file((*str$set(&t7, rt_concat(data_, s$154))), true, &err); if (UNLIKELY(err.kind)) goto failed; r; }))), RT_SPACE, -1, 7); str s6;     for (int64_t i6 = 0; rt_next_line(&l6, &s6); i6++) {     str *line_ = &s6;     if (!((!str$eq((*line_), s$13)))) continue;     list$str$append(&t9, str$clone(&(*line_)));     } } list$str$take(&t9); });
    list$str$set(&folders_, v5_0);
    }
    (void)(({ disk$look_(&data_, &folders_, &err); if (UNLIKELY(err.kind)) goto failed; }));
    if ((str$eq(command_, s$153))) {
    (void)(({ disk$show_changes_(&data_, &home_, &folders_, ({ int64_t r = rt_read_whole((*list$str$at(&(*args_), INT64_C(4), 10)), 10, 9223372036854775807u, 9223372036854775808u, "i64", &err); if (UNLIKELY(err.kind)) goto failed; r; }), &err); if (UNLIKELY(err.kind)) goto failed; }));
    } else {
    }
    } else {
    if ((str$eq(command_, s$155))) {
    (void)(({ disk$show_big_(&(*list$str$at(&(*args_), INT64_C(4), 12)), &home_, &err); if (UNLIKELY(err.kind)) goto failed; }));
    } else {
    if ((str$eq(command_, s$156))) {
    (void)(({ copies$show_copies_(&data_, &home_, &(*({ t10 = list$str$slice(&(*args_), INT64_C(4), INT64_MAX); &t10; })), &err); if (UNLIKELY(err.kind)) goto failed; }));
    } else {
    if ((str$eq(command_, s$157))) {
    (void)(({ seats$sit_(&data_, &(*list$str$at(&(*args_), INT64_C(4), 16)), &(*list$str$at(&(*args_), INT64_C(5), 16)), &(*str$set(&t14, rt_join(s$1, (*list$str$set(&t13, rt_splitlines((*str$set(&t12, rt_join(s$1, (*({ t11 = list$str$slice(&(*args_), INT64_C(6), INT64_MAX); &t11; }))))))))))), &err); if (UNLIKELY(err.kind)) goto failed; }));
    } else {
    if ((str$eq(command_, s$158))) {
    (void)(({ seats$leave_(&data_, &(*list$str$at(&(*args_), INT64_C(4), 18)), &err); if (UNLIKELY(err.kind)) goto failed; }));
    } else {
    if ((str$eq(command_, s$159))) {
    (void)(({ seats$show_who_(&data_, &home_, &(*list$seats$Use_$set(&t16, seats$read_uses_(&(*str$set(&t15, ({ str r = rt_read_file(s$160, true, &err); if (UNLIKELY(err.kind)) goto failed; r; })))))), &err); if (UNLIKELY(err.kind)) goto failed; }));
    } else {
    if ((str$eq(command_, s$161))) {
    ret = (({ bool r = seats$show_check_(&data_, &home_, &(*list$str$at(&(*args_), INT64_C(4), 22)), (!str$eq((*list$str$at(&(*args_), INT64_C(5), 22)), s$13)), &(*list$seats$Use_$set(&t18, seats$read_uses_(&(*str$set(&t17, ({ str r = rt_read_file(s$160, true, &err); if (UNLIKELY(err.kind)) goto failed; r; })))))), &err); if (UNLIKELY(err.kind)) goto failed; r; }) ? INT64_C(1) : INT64_C(0));
    goto done;
    } else {
    }
    }
    }
    }
    }
    }
    }
    ret = INT64_C(0);
    goto done;
    goto done;
failed:; *raised = err;
done:;
    str$drop(&t2);
    str$drop(&t3);
    str$drop(&t4);
    str$drop(&home_);
    str$drop(&data_);
    str$drop(&command_);
    str$drop(&t7);
    str$drop(&t8);
    list$str$drop(&t9);
    list$str$drop(&folders_);
    str$drop(&t12);
    list$str$drop(&t13);
    str$drop(&t14);
    str$drop(&t15);
    list$seats$Use_$drop(&t16);
    str$drop(&t17);
    list$seats$Use_$drop(&t18);
    return ret;
}
static void def$main_(list$str *restrict args_) {
    rt_error err = {0};
    IoError_ t2 = {0};
    str t4 = {0};
    ValueError_ t5 = {0};
    str t7 = {0};
    rt_leave(({ int64_t r = def$run_(&(*args_), &err); if (UNLIKELY(err.kind)) goto caught1; r; }));
    goto end1;
    caught1:; 
    if (err.kind == 2) { IoError_ *e = err.value; IoError_$set(&t2, *e); free(e); err = (rt_error){0};
    rt_exit((*str$set(&t4, ({     IoError_ *v3 = &t2; rt_text o = {0}, *out = &o; rt_put(out, s$162); IoError_$show(out, (*v3)); rt_finish(out); }))));
    goto end1; }
    if (err.kind == 1) { ValueError_ *e = err.value; ValueError_$set(&t5, *e); free(e); err = (rt_error){0};
    rt_exit((*str$set(&t7, ({     ValueError_ *v6 = &t5; rt_text o = {0}, *out = &o; rt_put(out, s$162); ValueError_$show(out, (*v6)); rt_finish(out); }))));
    goto end1; }
    end1:;
done:;
    IoError_$drop(&t2);
    str$drop(&t4);
    ValueError_$drop(&t5);
    str$drop(&t7);
}
static uint64_t tuple2$str$i64$hash(tuple2$str$i64 a) { uint64_t h = 0; h = rt_mix(h ^ str$hash(a.f0_), RT_ODD); h = rt_mix(h ^ int64_t$hash(a.f1_), RT_ODD); return h; }
static void tuple2$str$i64$show(rt_text *out, tuple2$str$i64 a) { rt_put_c(out, "(");  str$show(out, a.f0_); rt_put_c(out, ", ");  int64_t$show(out, a.f1_); rt_put_c(out, ")"); }
static uint64_t tuple2$str$str$hash(tuple2$str$str a) { uint64_t h = 0; h = rt_mix(h ^ str$hash(a.f0_), RT_ODD); h = rt_mix(h ^ str$hash(a.f1_), RT_ODD); return h; }
static bool tuple2$str$str$eq(tuple2$str$str a, tuple2$str$str b) { return str$eq(a.f0_, b.f0_) && str$eq(a.f1_, b.f1_); }
static void tuple2$str$str$show(rt_text *out, tuple2$str$str a) { rt_put_c(out, "(");  str$show(out, a.f0_); rt_put_c(out, ", ");  str$show(out, a.f1_); rt_put_c(out, ")"); }
static void rt_uncaught(const char *where, rt_error e) {
    rt_text o = {0}, *out = &o;
    switch (e.kind) { case 1: rt_put_c(out, "ValueError: "); ValueError_$show(out, *(ValueError_ *)e.value); break; case 2: rt_put_c(out, "IoError: "); IoError_$show(out, *(IoError_ *)e.value); break; }
    fflush(stdout), fprintf(stderr, "%s: ", where), rt_exit(rt_finish(out));
}
int main(int argc, char **argv) {
    rt_error err = {0};
    if (getentropy(&rt_seed, sizeof rt_seed)) rt_seed = (uint64_t)&argc;
    list$str args = rt_arguments(argc, argv);
    def$main_(&args);
    if (err.kind) rt_uncaught("main", err);
    list$str$drop(&args);
    return 0;
}


/*
 * Kodi runtime - embedded verbatim into every generated C translation unit.
 * Requires KD_SOURCE to be #defined to the Kodi source path beforehand.
 *
 * Memory model: values are never freed explicitly. Kodi programs are
 * short-lived batch computations (payroll runs), so the process exit is the
 * collector. All allocation goes through kd_alloc for a single failure path.
 */
#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef const char *kd_str;

#if defined(__GNUC__) || defined(__clang__)
#define KD_UNUSED __attribute__((unused))
#else
#define KD_UNUSED
#endif

static int kd_argc;
static char **kd_argv;

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noreturn, format(printf, 2, 3), cold))
#endif
static void kd_panic(int line, const char *fmt, ...) {
    va_list ap;
    fflush(stdout);
    fprintf(stderr, "%s:%d: runtime error: ", KD_SOURCE, line);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(70);
}

static void *kd_alloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) kd_panic(0, "out of memory");
    return p;
}

static void *kd_realloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) kd_panic(0, "out of memory");
    return q;
}

/* ---------------- checked integer arithmetic ---------------- */

static inline int64_t kd_iadd(int64_t a, int64_t b, int line) {
    int64_t r;
    if (__builtin_add_overflow(a, b, &r)) kd_panic(line, "integer overflow in %" PRId64 " + %" PRId64, a, b);
    return r;
}
static inline int64_t kd_isub(int64_t a, int64_t b, int line) {
    int64_t r;
    if (__builtin_sub_overflow(a, b, &r)) kd_panic(line, "integer overflow in %" PRId64 " - %" PRId64, a, b);
    return r;
}
static inline int64_t kd_imul(int64_t a, int64_t b, int line) {
    int64_t r;
    if (__builtin_mul_overflow(a, b, &r)) kd_panic(line, "integer overflow in %" PRId64 " * %" PRId64, a, b);
    return r;
}
static inline int64_t kd_idiv(int64_t a, int64_t b, int line) {
    if (b == 0) kd_panic(line, "integer division by zero");
    if (a == INT64_MIN && b == -1) kd_panic(line, "integer overflow in division");
    return a / b;
}
static inline int64_t kd_imod(int64_t a, int64_t b, int line) {
    if (b == 0) kd_panic(line, "integer modulo by zero");
    if (b == -1) return 0;
    return a % b;
}
static inline int64_t kd_ineg(int64_t a, int line) {
    if (a == INT64_MIN) kd_panic(line, "integer overflow in negation");
    return -a;
}
static inline int64_t kd_iabs(int64_t a, int line) { return a < 0 ? kd_ineg(a, line) : a; }
static inline int64_t kd_imin(int64_t a, int64_t b) { return a < b ? a : b; }
static inline int64_t kd_imax(int64_t a, int64_t b) { return a > b ? a : b; }
static inline double kd_nmin(double a, double b) { return a < b ? a : b; }
static inline double kd_nmax(double a, double b) { return a > b ? a : b; }

static inline int64_t kd_to_int(double x, int line) {
    if (!(x > -9223372036854775808.0 && x < 9223372036854775808.0))
        kd_panic(line, "number %g cannot be converted to int", x);
    return (int64_t)x;
}

/* Decimal-correct rounding: go through the shortest 15-digit decimal form
 * first so that 1.005 rounds to 1.01 as an accountant expects, not to 1.00
 * as its binary approximation (1.00499999...) would. Ties go away from 0. */
static double kd_round(double x, int64_t digits) {
    char buf[64];
    if (!isfinite(x)) return x;
    if (digits < 0) digits = 0;
    if (digits > 12) digits = 12;
    double f = pow(10.0, (double)digits);
    snprintf(buf, sizeof buf, "%.15g", x * f);
    return round(strtod(buf, NULL)) / f;
}

/* ---------------- strings ---------------- */

static kd_str kd_concat(kd_str a, kd_str b) {
    size_t la = strlen(a), lb = strlen(b);
    char *r = kd_alloc(la + lb + 1);
    memcpy(r, a, la);
    memcpy(r + la, b, lb + 1);
    return r;
}

static kd_str kd_fmt_alloc(const char *fmt, ...) {
    va_list ap, cp;
    va_start(ap, fmt);
    va_copy(cp, ap);
    int n = vsnprintf(NULL, 0, fmt, cp);
    va_end(cp);
    char *r = kd_alloc((size_t)n + 1);
    vsnprintf(r, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return r;
}

static kd_str kd_int_str(int64_t v) { return kd_fmt_alloc("%" PRId64, v); }
static kd_str kd_num_str(double v) { return kd_fmt_alloc("%.15g", v); }
static kd_str kd_bool_str(bool v) { return v ? "true" : "false"; }
static kd_str kd_str_str(kd_str s) { return s; }

static kd_str kd_fmt(double v, int64_t decimals) {
    if (decimals < 0) decimals = 0;
    if (decimals > 12) decimals = 12;
    return kd_fmt_alloc("%.*f", (int)decimals, kd_round(v, decimals));
}

/* 1234567.891 -> "1,234,567.89" */
static kd_str kd_money(double v) {
    if (!isfinite(v)) return kd_num_str(v);
    double r = kd_round(v, 2);
    bool neg = r < 0;
    double a = fabs(r);
    long long whole = (long long)a;
    long long cents = llround((a - (double)whole) * 100.0);
    if (cents == 100) whole++, cents = 0;
    char digits[32], out[64];
    int nd = snprintf(digits, sizeof digits, "%lld", whole);
    int o = 0;
    if (neg && (whole || cents)) out[o++] = '-';
    for (int i = 0; i < nd; i++) {
        if (i && (nd - i) % 3 == 0) out[o++] = ',';
        out[o++] = digits[i];
    }
    snprintf(out + o, sizeof out - (size_t)o, ".%02lld", cents);
    return kd_fmt_alloc("%s", out);
}

static kd_str kd_pad(kd_str s, int64_t width, bool left) {
    size_t len = strlen(s);
    if (width <= 0 || (size_t)width <= len) return s;
    size_t w = (size_t)width;
    char *r = kd_alloc(w + 1);
    if (left) {
        memset(r, ' ', w - len);
        memcpy(r + (w - len), s, len);
    } else {
        memcpy(r, s, len);
        memset(r + len, ' ', w - len);
    }
    r[w] = '\0';
    return r;
}

/* ---------------- I/O ---------------- */

static inline void kd_print_int(int64_t v) { printf("%" PRId64, v); }
static inline void kd_print_num(double v) { printf("%.15g", v); }
static inline void kd_print_bool(bool v) { fputs(v ? "true" : "false", stdout); }
static inline void kd_print_str(kd_str s) { fputs(s, stdout); }
static inline void kd_print_nl(void) { putchar('\n'); }

static double kd_arg_num(int64_t i, double fallback, int line) {
    if (i < 1 || i >= kd_argc) return fallback;
    const char *s = kd_argv[i];
    char *end;
    /* accept "150,000" and "150_000" as well as plain numbers */
    char buf[128];
    size_t n = 0;
    for (const char *p = s; *p && n + 1 < sizeof buf; p++)
        if (*p != ',' && *p != '_') buf[n++] = *p;
    buf[n] = '\0';
    double v = strtod(buf, &end);
    if (end == buf || *end != '\0') kd_panic(line, "command-line argument %" PRId64 " ('%s') is not a number", i, s);
    return v;
}

static kd_str kd_arg_str(int64_t i, kd_str fallback) {
    return (i >= 1 && i < kd_argc) ? kd_argv[i] : fallback;
}

static inline void kd_assert(bool cond, kd_str msg, int line) {
    if (!cond) kd_panic(line, "assertion failed: %s", msg);
}

static inline void kd_exit(int64_t code) {
    fflush(stdout);
    exit((int)code);
}

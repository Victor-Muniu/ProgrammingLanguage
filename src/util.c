#include "common.h"

/* ---------- memory ---------- */

void fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("kodic: fatal: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(2);
}

void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) fatal("out of memory (%zu bytes)", n);
    return p;
}

void *xcalloc(size_t count, size_t size) {
    void *p = calloc(count ? count : 1, size ? size : 1);
    if (!p) fatal("out of memory");
    return p;
}

void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) fatal("out of memory (%zu bytes)", n);
    return q;
}

char *xstrndup(const char *s, size_t n) {
    char *d = xmalloc(n + 1);
    memcpy(d, s, n);
    d[n] = '\0';
    return d;
}

char *xstrdup(const char *s) { return xstrndup(s, strlen(s)); }

/* ---------- string builder ---------- */

void sb_reserve(StrBuf *sb, size_t extra) {
    if (sb->len + extra + 1 <= sb->cap) return;
    size_t cap = sb->cap ? sb->cap : 256;
    while (cap < sb->len + extra + 1) cap *= 2;
    sb->buf = xrealloc(sb->buf, cap);
    sb->cap = cap;
}

void sb_putn(StrBuf *sb, const char *s, size_t n) {
    sb_reserve(sb, n);
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
}

void sb_putc(StrBuf *sb, char c) { sb_putn(sb, &c, 1); }
void sb_puts(StrBuf *sb, const char *s) { sb_putn(sb, s, strlen(s)); }

void sb_vprintf(StrBuf *sb, const char *fmt, va_list ap) {
    va_list cp;
    va_copy(cp, ap);
    int n = vsnprintf(NULL, 0, fmt, cp);
    va_end(cp);
    if (n < 0) fatal("vsnprintf failed");
    sb_reserve(sb, (size_t)n);
    vsnprintf(sb->buf + sb->len, (size_t)n + 1, fmt, ap);
    sb->len += (size_t)n;
}

void sb_printf(StrBuf *sb, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    sb_vprintf(sb, fmt, ap);
    va_end(ap);
}

char *sb_take(StrBuf *sb) {
    if (!sb->buf) return xstrdup("");
    char *b = sb->buf;
    sb->buf = NULL;
    sb->len = sb->cap = 0;
    return b;
}

/* ---------- diagnostics (rustc/clang-style with source excerpt) ---------- */

static const Source *g_src;
static bool g_color;
static int g_errors, g_warnings;

void diag_init(const Source *src, bool color) {
    g_src = src;
    g_color = color;
    g_errors = g_warnings = 0;
}

static void print_excerpt(Pos p, const char *accent) {
    if (!g_src || p.line <= 0) return;
    const char *s = g_src->text, *end = s + g_src->len;
    for (int line = 1; line < p.line && s < end; s++)
        if (*s == '\n') line++;
    const char *e = s;
    while (e < end && *e != '\n') e++;
    fprintf(stderr, " %5d | %.*s\n       | ", p.line, (int)(e - s), s);
    for (int i = 1; i < p.col; i++) fputc(s[i - 1] == '\t' ? '\t' : ' ', stderr);
    fprintf(stderr, "%s^%s\n", g_color ? accent : "", g_color ? "\x1b[0m" : "");
}

static void vdiag(const char *kind, const char *accent, Pos p, const char *fmt, va_list ap) {
    const char *bold = g_color ? "\x1b[1m" : "", *reset = g_color ? "\x1b[0m" : "";
    fprintf(stderr, "%s%s:%d:%d: %s%s%s: %s", bold, g_src ? g_src->path : "<input>", p.line, p.col,
            g_color ? accent : "", kind, reset, bold);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "%s\n", reset);
    print_excerpt(p, accent);
}

void diag_error(Pos p, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vdiag("error", "\x1b[31;1m", p, fmt, ap);
    va_end(ap);
    g_errors++;
}

void diag_warning(Pos p, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vdiag("warning", "\x1b[35;1m", p, fmt, ap);
    va_end(ap);
    g_warnings++;
}

void diag_note(Pos p, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vdiag("note", "\x1b[36;1m", p, fmt, ap);
    va_end(ap);
}

int diag_error_count(void) { return g_errors; }
int diag_warning_count(void) { return g_warnings; }

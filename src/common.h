/*
 * Kodi compiler - shared utilities: allocation, growable vectors,
 * string builder and diagnostics.
 */
#ifndef KODI_COMMON_H
#define KODI_COMMON_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KODI_VERSION "1.0.0"

#if defined(__GNUC__) || defined(__clang__)
#define KD_PRINTF(fmt_idx, arg_idx) __attribute__((format(printf, fmt_idx, arg_idx)))
#define KD_NORETURN __attribute__((noreturn))
#else
#define KD_PRINTF(fmt_idx, arg_idx)
#define KD_NORETURN
#endif

/* ---------- memory ---------- */
void *xmalloc(size_t n);
void *xcalloc(size_t count, size_t size);
void *xrealloc(void *p, size_t n);
char *xstrndup(const char *s, size_t n);
char *xstrdup(const char *s);
KD_NORETURN void fatal(const char *fmt, ...) KD_PRINTF(1, 2);

/* ---------- growable vectors ---------- */
#define VEC(T)        \
    struct {          \
        T *items;     \
        size_t len;   \
        size_t cap;   \
    }

#define vec_push(v, x)                                                        \
    do {                                                                      \
        if ((v)->len == (v)->cap) {                                           \
            (v)->cap = (v)->cap ? (v)->cap * 2 : 8;                           \
            (v)->items = xrealloc((v)->items, (v)->cap * sizeof *(v)->items); \
        }                                                                     \
        (v)->items[(v)->len++] = (x);                                         \
    } while (0)

/* ---------- string builder ---------- */
typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} StrBuf;

void sb_reserve(StrBuf *sb, size_t extra);
void sb_putc(StrBuf *sb, char c);
void sb_puts(StrBuf *sb, const char *s);
void sb_putn(StrBuf *sb, const char *s, size_t n);
void sb_printf(StrBuf *sb, const char *fmt, ...) KD_PRINTF(2, 3);
void sb_vprintf(StrBuf *sb, const char *fmt, va_list ap);
char *sb_take(StrBuf *sb); /* returns NUL-terminated buffer, resets sb */

/* ---------- source + diagnostics ---------- */
typedef struct {
    int line;
    int col;
} Pos;

typedef struct {
    const char *path;
    const char *text;
    size_t len;
} Source;

void diag_init(const Source *src, bool color);
void diag_error(Pos p, const char *fmt, ...) KD_PRINTF(2, 3);
void diag_warning(Pos p, const char *fmt, ...) KD_PRINTF(2, 3);
void diag_note(Pos p, const char *fmt, ...) KD_PRINTF(2, 3);
int diag_error_count(void);
int diag_warning_count(void);

#endif

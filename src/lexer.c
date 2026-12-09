#include "lexer.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>

static const char *const kind_names[] = {
#define X(k, s) s,
    TOKEN_KINDS(X)
#undef X
};

static const char *const kind_ids[] = {
#define X(k, s) #k,
    TOKEN_KINDS(X)
#undef X
};

const char *token_kind_name(TokenKind k) { return k < T_COUNT ? kind_names[k] : "?"; }
const char *token_kind_id(TokenKind k) { return k < T_COUNT ? kind_ids[k] : "?"; }

static const struct {
    const char *word;
    TokenKind kind;
} keywords[] = {
    {"fn", T_FN},       {"let", T_LET},     {"var", T_VAR},     {"const", T_CONST},
    {"struct", T_STRUCT}, {"if", T_IF},     {"elif", T_ELIF},   {"else", T_ELSE},
    {"while", T_WHILE}, {"for", T_FOR},     {"in", T_IN},       {"break", T_BREAK},
    {"continue", T_CONTINUE}, {"return", T_RETURN}, {"true", T_TRUE}, {"false", T_FALSE},
    {"and", T_AND},     {"or", T_OR},       {"not", T_NOT},
};

typedef struct {
    const Source *src;
    const char *p, *end;
    int line, col;
    TokenList toks;
} Lexer;

static char peek(const Lexer *L, size_t ahead) {
    return L->p + ahead < L->end ? L->p[ahead] : '\0';
}

static char advance(Lexer *L) {
    char c = *L->p++;
    if (c == '\n') {
        L->line++;
        L->col = 1;
    } else {
        L->col++;
    }
    return c;
}

static Pos here(const Lexer *L) { return (Pos){L->line, L->col}; }

static void skip_trivia(Lexer *L) {
    for (;;) {
        char c = peek(L, 0);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            advance(L);
        } else if (c == '/' && peek(L, 1) == '/') {
            while (L->p < L->end && peek(L, 0) != '\n') advance(L);
        } else if (c == '/' && peek(L, 1) == '*') {
            Pos start = here(L);
            advance(L), advance(L);
            int depth = 1; /* block comments nest */
            while (L->p < L->end && depth > 0) {
                if (peek(L, 0) == '/' && peek(L, 1) == '*') {
                    advance(L), advance(L), depth++;
                } else if (peek(L, 0) == '*' && peek(L, 1) == '/') {
                    advance(L), advance(L), depth--;
                } else {
                    advance(L);
                }
            }
            if (depth > 0) diag_error(start, "unterminated block comment");
        } else {
            return;
        }
    }
}

static void emit(Lexer *L, Token t) { vec_push(&L->toks, t); }

static void lex_number(Lexer *L, Token *t) {
    StrBuf digits = {0};
    bool is_float = false;
    while (isdigit((unsigned char)peek(L, 0)) || peek(L, 0) == '_') {
        char c = advance(L);
        if (c != '_') sb_putc(&digits, c);
    }
    /* fractional part: a '.' followed by a digit ('..' is the range operator) */
    if (peek(L, 0) == '.' && isdigit((unsigned char)peek(L, 1))) {
        is_float = true;
        sb_putc(&digits, advance(L));
        while (isdigit((unsigned char)peek(L, 0)) || peek(L, 0) == '_') {
            char c = advance(L);
            if (c != '_') sb_putc(&digits, c);
        }
    }
    if (peek(L, 0) == 'e' || peek(L, 0) == 'E') {
        size_t k = 1;
        if (peek(L, 1) == '+' || peek(L, 1) == '-') k = 2;
        if (isdigit((unsigned char)peek(L, k))) {
            is_float = true;
            while (k--) sb_putc(&digits, advance(L));
            while (isdigit((unsigned char)peek(L, 0))) sb_putc(&digits, advance(L));
        }
    }
    if (isalpha((unsigned char)peek(L, 0)))
        diag_error(here(L), "invalid character '%c' in numeric literal", peek(L, 0));

    char *text = sb_take(&digits);
    errno = 0;
    if (is_float) {
        t->kind = T_NUM;
        t->as.fval = strtod(text, NULL);
        if (errno == ERANGE && isinf(t->as.fval)) diag_error(t->pos, "number literal out of range");
    } else {
        t->kind = T_INT;
        unsigned long long v = strtoull(text, NULL, 10);
        if (errno == ERANGE || v > (unsigned long long)INT64_MAX)
            diag_error(t->pos, "integer literal '%s' does not fit in 64 bits", text);
        t->as.ival = (int64_t)v;
    }
    free(text);
}

static void lex_string(Lexer *L, Token *t) {
    StrBuf val = {0};
    advance(L); /* opening quote */
    for (;;) {
        if (L->p >= L->end || peek(L, 0) == '\n') {
            diag_error(t->pos, "unterminated string literal");
            break;
        }
        char c = advance(L);
        if (c == '"') break;
        if (c == '\\') {
            Pos esc = here(L);
            char e = L->p < L->end ? advance(L) : '\0';
            switch (e) {
            case 'n': sb_putc(&val, '\n'); break;
            case 't': sb_putc(&val, '\t'); break;
            case 'r': sb_putc(&val, '\r'); break;
            case '\\': sb_putc(&val, '\\'); break;
            case '"': sb_putc(&val, '"'); break;
            default: diag_error(esc, "unknown escape sequence '\\%c'", e);
            }
        } else {
            sb_putc(&val, c);
        }
    }
    t->kind = T_STR;
    t->as.sval = sb_take(&val);
}

TokenList lex(const Source *src) {
    Lexer L = {.src = src, .p = src->text, .end = src->text + src->len, .line = 1, .col = 1};

    for (;;) {
        skip_trivia(&L);
        Token t = {.pos = here(&L), .start = L.p};
        if (L.p >= L.end) {
            t.kind = T_EOF;
            emit(&L, t);
            break;
        }
        char c = peek(&L, 0);

        if (isalpha((unsigned char)c) || c == '_') {
            while (isalnum((unsigned char)peek(&L, 0)) || peek(&L, 0) == '_') advance(&L);
            t.len = (int)(L.p - t.start);
            t.kind = T_IDENT;
            for (size_t i = 0; i < sizeof keywords / sizeof *keywords; i++) {
                if ((int)strlen(keywords[i].word) == t.len && !memcmp(keywords[i].word, t.start, (size_t)t.len)) {
                    t.kind = keywords[i].kind;
                    break;
                }
            }
            if (t.kind == T_IDENT) t.as.sval = xstrndup(t.start, (size_t)t.len);
            emit(&L, t);
            continue;
        }
        if (isdigit((unsigned char)c)) {
            lex_number(&L, &t);
            t.len = (int)(L.p - t.start);
            emit(&L, t);
            continue;
        }
        if (c == '"') {
            lex_string(&L, &t);
            t.len = (int)(L.p - t.start);
            emit(&L, t);
            continue;
        }

        char n = peek(&L, 1);
        int width = 1;
        switch (c) {
        case '(': t.kind = T_LPAREN; break;
        case ')': t.kind = T_RPAREN; break;
        case '{': t.kind = T_LBRACE; break;
        case '}': t.kind = T_RBRACE; break;
        case '[': t.kind = T_LBRACKET; break;
        case ']': t.kind = T_RBRACKET; break;
        case ',': t.kind = T_COMMA; break;
        case ':': t.kind = T_COLON; break;
        case ';': t.kind = T_SEMI; break;
        case '%': t.kind = T_PERCENT; break;
        case '.': t.kind = n == '.' ? (width = 2, T_DOTDOT) : T_DOT; break;
        case '+': t.kind = n == '=' ? (width = 2, T_PLUS_ASSIGN) : T_PLUS; break;
        case '*': t.kind = n == '=' ? (width = 2, T_STAR_ASSIGN) : T_STAR; break;
        case '/': t.kind = n == '=' ? (width = 2, T_SLASH_ASSIGN) : T_SLASH; break;
        case '-':
            t.kind = n == '>' ? (width = 2, T_ARROW) : n == '=' ? (width = 2, T_MINUS_ASSIGN) : T_MINUS;
            break;
        case '=': t.kind = n == '=' ? (width = 2, T_EQ) : T_ASSIGN; break;
        case '<': t.kind = n == '=' ? (width = 2, T_LE) : T_LT; break;
        case '>': t.kind = n == '=' ? (width = 2, T_GE) : T_GT; break;
        case '!':
            if (n == '=') {
                t.kind = T_NE;
                width = 2;
                break;
            }
            /* fallthrough */
        default:
            if (c == '!')
                diag_error(t.pos, "unexpected character '!' (use 'not' for logical negation)");
            else if (isprint((unsigned char)c))
                diag_error(t.pos, "unexpected character '%c'", c);
            else
                diag_error(t.pos, "unexpected byte 0x%02x", (unsigned char)c);
            advance(&L);
            continue;
        }
        while (width--) advance(&L);
        t.len = (int)(L.p - t.start);
        emit(&L, t);
    }
    return L.toks;
}

#ifndef KODI_LEXER_H
#define KODI_LEXER_H

#include "common.h"

#define TOKEN_KINDS(X)                     \
    X(T_EOF, "end of file")                \
    X(T_IDENT, "identifier")               \
    X(T_INT, "integer literal")            \
    X(T_NUM, "number literal")             \
    X(T_STR, "string literal")             \
    /* keywords */                         \
    X(T_FN, "'fn'")                        \
    X(T_LET, "'let'")                      \
    X(T_VAR, "'var'")                      \
    X(T_CONST, "'const'")                  \
    X(T_STRUCT, "'struct'")                \
    X(T_IF, "'if'")                        \
    X(T_ELIF, "'elif'")                    \
    X(T_ELSE, "'else'")                    \
    X(T_WHILE, "'while'")                  \
    X(T_FOR, "'for'")                      \
    X(T_IN, "'in'")                        \
    X(T_BREAK, "'break'")                  \
    X(T_CONTINUE, "'continue'")            \
    X(T_RETURN, "'return'")                \
    X(T_TRUE, "'true'")                    \
    X(T_FALSE, "'false'")                  \
    X(T_AND, "'and'")                      \
    X(T_OR, "'or'")                        \
    X(T_NOT, "'not'")                      \
    /* punctuation */                      \
    X(T_LPAREN, "'('")                     \
    X(T_RPAREN, "')'")                     \
    X(T_LBRACE, "'{'")                     \
    X(T_RBRACE, "'}'")                     \
    X(T_LBRACKET, "'['")                   \
    X(T_RBRACKET, "']'")                   \
    X(T_COMMA, "','")                      \
    X(T_COLON, "':'")                      \
    X(T_SEMI, "';'")                       \
    X(T_DOT, "'.'")                        \
    X(T_DOTDOT, "'..'")                    \
    X(T_ARROW, "'->'")                     \
    X(T_PLUS, "'+'")                       \
    X(T_MINUS, "'-'")                      \
    X(T_STAR, "'*'")                       \
    X(T_SLASH, "'/'")                      \
    X(T_PERCENT, "'%'")                    \
    X(T_ASSIGN, "'='")                     \
    X(T_PLUS_ASSIGN, "'+='")               \
    X(T_MINUS_ASSIGN, "'-='")              \
    X(T_STAR_ASSIGN, "'*='")               \
    X(T_SLASH_ASSIGN, "'/='")              \
    X(T_EQ, "'=='")                        \
    X(T_NE, "'!='")                        \
    X(T_LT, "'<'")                         \
    X(T_LE, "'<='")                        \
    X(T_GT, "'>'")                         \
    X(T_GE, "'>='")

typedef enum {
#define X(k, s) k,
    TOKEN_KINDS(X)
#undef X
    T_COUNT
} TokenKind;

typedef struct {
    TokenKind kind;
    Pos pos;
    const char *start; /* points into source text */
    int len;
    union {
        int64_t ival;
        double fval;
        char *sval; /* decoded string literal / identifier */
    } as;
} Token;

typedef VEC(Token) TokenList;

const char *token_kind_name(TokenKind k);
const char *token_kind_id(TokenKind k);

/* Tokenises the whole source. Errors are reported through diag_*. */
TokenList lex(const Source *src);

#endif

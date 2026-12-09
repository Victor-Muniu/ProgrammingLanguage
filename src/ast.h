#ifndef KODI_AST_H
#define KODI_AST_H

#include "common.h"
#include "lexer.h"

/* ============================ types ============================ */

typedef enum { TY_ERROR, TY_VOID, TY_INT, TY_NUM, TY_BOOL, TY_STR, TY_ARRAY, TY_STRUCT } TypeKind;

typedef struct StructDecl StructDecl;

typedef struct Type {
    TypeKind kind;
    int id;              /* unique, used for C name mangling */
    struct Type *elem;   /* TY_ARRAY */
    StructDecl *sd;      /* TY_STRUCT */
} Type;

extern Type *ty_error, *ty_void, *ty_int, *ty_num, *ty_bool, *ty_str;

void types_init(void);
Type *type_array_of(Type *elem); /* interned: identical element => identical Type* */
Type *type_struct_new(StructDecl *sd);
const char *type_name(const Type *t); /* human readable, e.g. "[num]" */
bool type_is_numeric(const Type *t);
bool type_is_scalar(const Type *t); /* int, num, bool, str */

typedef VEC(Type *) TypeList;
const TypeList *types_all(void); /* every composite type in creation order */

/* Syntactic type as written in source: `num`, `[str]`, `Employee`. */
typedef struct TypeRef {
    Pos pos;
    char *name;          /* NULL for array */
    struct TypeRef *elem;
} TypeRef;

/* ============================ symbols ============================ */

typedef enum { SYM_LOCAL, SYM_PARAM, SYM_CONST, SYM_LOOP } SymbolKind;

typedef struct Symbol {
    SymbolKind kind;
    char *name;
    char *cname;  /* unique C identifier */
    Type *type;
    Pos pos;
    bool mutable_;
    bool used;
    int const_index; /* SYM_CONST: declaration order, for use-before-init checks */
} Symbol;

/* ============================ expressions ============================ */

typedef enum {
    E_INT, E_NUM, E_STR, E_BOOL,
    E_IDENT, E_UNARY, E_BINARY, E_CALL, E_INDEX, E_FIELD, E_ARRAY, E_STRUCT_LIT
} ExprKind;

typedef struct Expr Expr;
typedef VEC(Expr *) ExprList;
typedef struct FnDecl FnDecl;

typedef enum {
    B_NONE,
    B_PRINT, B_WRITE, B_STR, B_MONEY, B_FMT, B_LPAD, B_RPAD,
    B_MIN, B_MAX, B_ABS, B_FLOOR, B_CEIL, B_ROUND, B_POW, B_SQRT,
    B_TO_INT, B_TO_NUM, B_LEN, B_PUSH,
    B_ARG_COUNT, B_ARG_NUM, B_ARG_STR, B_ASSERT, B_EXIT,
} Builtin;

typedef struct {
    Pos pos;
    char *name;
    Expr *value;
} FieldInit;

struct Expr {
    ExprKind kind;
    Pos pos;
    Type *type; /* filled by sema */
    union {
        int64_t ival;
        double fval;
        char *sval;
        bool bval;
        struct { char *name; Symbol *sym; } ident;
        struct { TokenKind op; Expr *operand; } unary;
        struct { TokenKind op; Expr *lhs, *rhs; } binary;
        struct { char *name; ExprList args; FnDecl *fn; Builtin builtin; } call;
        struct { Expr *base, *index; } index;
        struct { Expr *base; char *name; int field_index; } field;
        struct { ExprList elems; } array;
        struct { char *name; VEC(FieldInit) inits; StructDecl *sd; Expr **ordered; } slit;
    } as;
};

/* ============================ statements ============================ */

typedef enum {
    S_LET, S_ASSIGN, S_EXPR, S_IF, S_WHILE, S_FOR, S_BREAK, S_CONTINUE, S_RETURN, S_BLOCK
} StmtKind;

typedef struct Stmt Stmt;
typedef VEC(Stmt *) StmtList;

struct Stmt {
    StmtKind kind;
    Pos pos;
    union {
        struct { bool is_var; char *name; TypeRef *tref; Expr *init; Symbol *sym; } let;
        struct { TokenKind op; Expr *target, *value; } assign;
        Expr *expr;
        struct { Expr *cond; Stmt *then_; Stmt *else_; } if_;
        struct { Expr *cond; Stmt *body; } while_;
        struct { char *var; Pos var_pos; Expr *start, *end; Stmt *body; Symbol *sym; } for_;
        struct { Expr *value; } ret;
        struct { StmtList stmts; } block;
    } as;
};

/* ============================ declarations ============================ */

typedef struct {
    Pos pos;
    char *name;
    TypeRef *tref;
    Type *type;
    Symbol *sym;
} Param;

struct FnDecl {
    Pos pos;
    char *name;
    VEC(Param) params;
    TypeRef *ret_ref; /* NULL => void */
    Type *ret;
    Stmt *body;
    bool used;
};

typedef struct {
    Pos pos;
    char *name;
    TypeRef *tref;
    Type *type;
} Field;

struct StructDecl {
    Pos pos;
    char *name;
    VEC(Field) fields;
    Type *type;
    int visit; /* cycle detection / topological emission */
};

typedef struct {
    Pos pos;
    char *name;
    TypeRef *tref;
    Expr *init;
    Symbol *sym;
} ConstDecl;

typedef enum { D_FN, D_STRUCT, D_CONST } DeclKind;

typedef struct {
    DeclKind kind;
    union {
        FnDecl *fn;
        StructDecl *sd;
        ConstDecl *cd;
    } as;
} Decl;

typedef struct {
    VEC(Decl) decls;
} Program;

/* ============================ helpers ============================ */

Expr *expr_new(ExprKind k, Pos p);
Stmt *stmt_new(StmtKind k, Pos p);
void ast_dump(FILE *out, const Program *prog);

#endif

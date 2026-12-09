/*
 * Recursive-descent parser with precedence climbing for binary operators.
 *
 * Error recovery is panic-mode: after a syntax error the parser skips to a
 * synchronisation point (';', '}' or a statement/declaration keyword) and
 * suppresses further errors until it has consumed a token successfully, so
 * one typo yields one diagnostic.
 */
#include "parser.h"

typedef struct {
    const TokenList *toks;
    size_t i;
    bool panic;
    int no_struct_lit; /* >0 while parsing `if`/`while`/`for` headers */
} Parser;

static const Token *cur(const Parser *P) { return &P->toks->items[P->i]; }
static const Token *peek_at(const Parser *P, size_t k) {
    size_t j = P->i + k;
    return &P->toks->items[j < P->toks->len ? j : P->toks->len - 1];
}
static bool at(const Parser *P, TokenKind k) { return cur(P)->kind == k; }

static const Token *bump(Parser *P) {
    const Token *t = cur(P);
    if (t->kind != T_EOF) P->i++;
    P->panic = false;
    return t;
}

static bool accept(Parser *P, TokenKind k) {
    if (!at(P, k)) return false;
    bump(P);
    return true;
}

static void error_at(Parser *P, const Token *t, const char *fmt, const char *arg) {
    if (P->panic) return;
    P->panic = true;
    diag_error(t->pos, fmt, arg);
}

static const Token *expect(Parser *P, TokenKind k, const char *context) {
    if (at(P, k)) return bump(P);
    if (!P->panic) {
        P->panic = true;
        diag_error(cur(P)->pos, "expected %s %s, found %s", token_kind_name(k), context,
                   token_kind_name(cur(P)->kind));
    }
    return NULL;
}

static void synchronize(Parser *P) {
    while (!at(P, T_EOF)) {
        switch (cur(P)->kind) {
        case T_SEMI: bump(P); return;
        case T_RBRACE:
        case T_LET: case T_VAR: case T_IF: case T_WHILE: case T_FOR:
        case T_RETURN: case T_BREAK: case T_CONTINUE:
        case T_FN: case T_STRUCT: case T_CONST:
            P->panic = false;
            return;
        default: P->i++;
        }
    }
}

static char *ident_or_placeholder(Parser *P, const char *context) {
    const Token *t = expect(P, T_IDENT, context);
    return t ? t->as.sval : xstrdup("<missing>");
}

/* ---------------------------- types ---------------------------- */

static TypeRef *parse_type(Parser *P) {
    TypeRef *t = xcalloc(1, sizeof *t);
    t->pos = cur(P)->pos;
    if (accept(P, T_LBRACKET)) {
        t->elem = parse_type(P);
        expect(P, T_RBRACKET, "to close array type");
    } else {
        t->name = ident_or_placeholder(P, "as type name");
    }
    return t;
}

/* ---------------------------- expressions ---------------------------- */

static Expr *parse_expr(Parser *P);

static int binary_prec(TokenKind k) {
    switch (k) {
    case T_OR: return 1;
    case T_AND: return 2;
    case T_EQ: case T_NE: return 3;
    case T_LT: case T_LE: case T_GT: case T_GE: return 4;
    case T_PLUS: case T_MINUS: return 5;
    case T_STAR: case T_SLASH: case T_PERCENT: return 6;
    default: return 0;
    }
}

static void parse_args(Parser *P, ExprList *out, TokenKind close, const char *what) {
    if (!at(P, close)) {
        do {
            if (at(P, close)) break; /* trailing comma */
            vec_push(out, parse_expr(P));
        } while (accept(P, T_COMMA));
    }
    expect(P, close, what);
}

static Expr *parse_primary(Parser *P) {
    const Token *t = cur(P);
    Expr *e;
    switch (t->kind) {
    case T_INT:
        bump(P);
        e = expr_new(E_INT, t->pos);
        e->as.ival = t->as.ival;
        return e;
    case T_NUM:
        bump(P);
        e = expr_new(E_NUM, t->pos);
        e->as.fval = t->as.fval;
        return e;
    case T_STR:
        bump(P);
        e = expr_new(E_STR, t->pos);
        e->as.sval = t->as.sval;
        return e;
    case T_TRUE:
    case T_FALSE:
        bump(P);
        e = expr_new(E_BOOL, t->pos);
        e->as.bval = t->kind == T_TRUE;
        return e;
    case T_LPAREN: {
        bump(P);
        int saved = P->no_struct_lit;
        P->no_struct_lit = 0; /* parentheses re-enable struct literals */
        e = parse_expr(P);
        P->no_struct_lit = saved;
        expect(P, T_RPAREN, "to close parenthesised expression");
        return e;
    }
    case T_LBRACKET:
        bump(P);
        e = expr_new(E_ARRAY, t->pos);
        parse_args(P, &e->as.array.elems, T_RBRACKET, "to close array literal");
        return e;
    case T_IDENT:
        bump(P);
        if (at(P, T_LPAREN)) {
            bump(P);
            e = expr_new(E_CALL, t->pos);
            e->as.call.name = t->as.sval;
            parse_args(P, &e->as.call.args, T_RPAREN, "to close argument list");
            return e;
        }
        /* `Name { field: value, ... }` - disabled in control-flow headers so
         * that `if x { ... }` is not mistaken for a struct literal. */
        if (at(P, T_LBRACE) && !P->no_struct_lit &&
            (peek_at(P, 1)->kind == T_RBRACE ||
             (peek_at(P, 1)->kind == T_IDENT && peek_at(P, 2)->kind == T_COLON))) {
            bump(P);
            e = expr_new(E_STRUCT_LIT, t->pos);
            e->as.slit.name = t->as.sval;
            while (!at(P, T_RBRACE) && !at(P, T_EOF)) {
                FieldInit fi = {.pos = cur(P)->pos};
                fi.name = ident_or_placeholder(P, "as field name");
                expect(P, T_COLON, "after field name");
                fi.value = parse_expr(P);
                vec_push(&e->as.slit.inits, fi);
                if (!accept(P, T_COMMA)) break;
            }
            expect(P, T_RBRACE, "to close struct literal");
            return e;
        }
        e = expr_new(E_IDENT, t->pos);
        e->as.ident.name = t->as.sval;
        return e;
    default:
        error_at(P, t, "expected an expression, found %s", token_kind_name(t->kind));
        if (!at(P, T_EOF) && !at(P, T_SEMI) && !at(P, T_RBRACE)) bump(P), P->panic = true;
        return expr_new(E_INT, t->pos); /* placeholder keeps the tree well-formed */
    }
}

static Expr *parse_postfix(Parser *P) {
    Expr *e = parse_primary(P);
    for (;;) {
        const Token *t = cur(P);
        if (accept(P, T_LBRACKET)) {
            Expr *ix = expr_new(E_INDEX, t->pos);
            ix->as.index.base = e;
            ix->as.index.index = parse_expr(P);
            expect(P, T_RBRACKET, "to close index");
            e = ix;
        } else if (accept(P, T_DOT)) {
            Expr *f = expr_new(E_FIELD, t->pos);
            f->as.field.base = e;
            f->as.field.name = ident_or_placeholder(P, "after '.'");
            e = f;
        } else if (at(P, T_LPAREN)) {
            error_at(P, t, "only named functions can be called%s", "");
            return e;
        } else {
            return e;
        }
    }
}

static Expr *parse_unary(Parser *P) {
    const Token *t = cur(P);
    if (t->kind == T_MINUS || t->kind == T_NOT || t->kind == T_PLUS) {
        bump(P);
        Expr *operand = parse_unary(P);
        if (t->kind == T_PLUS) return operand;
        Expr *e = expr_new(E_UNARY, t->pos);
        e->as.unary.op = t->kind;
        e->as.unary.operand = operand;
        return e;
    }
    return parse_postfix(P);
}

static Expr *parse_binary(Parser *P, int min_prec) {
    Expr *lhs = parse_unary(P);
    for (;;) {
        const Token *op = cur(P);
        int prec = binary_prec(op->kind);
        if (prec == 0 || prec < min_prec) return lhs;
        bump(P);
        Expr *rhs = parse_binary(P, prec + 1); /* all binary operators are left-associative */
        Expr *e = expr_new(E_BINARY, op->pos);
        e->as.binary.op = op->kind;
        e->as.binary.lhs = lhs;
        e->as.binary.rhs = rhs;
        lhs = e;
    }
}

static Expr *parse_expr(Parser *P) { return parse_binary(P, 1); }

static Expr *parse_header_expr(Parser *P) {
    P->no_struct_lit++;
    Expr *e = parse_expr(P);
    P->no_struct_lit--;
    return e;
}

/* ---------------------------- statements ---------------------------- */

static Stmt *parse_stmt(Parser *P);

static Stmt *parse_block(Parser *P) {
    Stmt *b = stmt_new(S_BLOCK, cur(P)->pos);
    if (!expect(P, T_LBRACE, "to open block")) {
        synchronize(P);
        if (!at(P, T_LBRACE)) return b;
        bump(P);
    }
    while (!at(P, T_RBRACE) && !at(P, T_EOF)) {
        size_t before = P->i;
        vec_push(&b->as.block.stmts, parse_stmt(P));
        if (P->panic) synchronize(P);
        if (P->i == before) bump(P); /* guarantee progress */
    }
    expect(P, T_RBRACE, "to close block");
    return b;
}

static Stmt *parse_if(Parser *P) {
    Stmt *s = stmt_new(S_IF, cur(P)->pos);
    bump(P); /* if / elif */
    s->as.if_.cond = parse_header_expr(P);
    s->as.if_.then_ = parse_block(P);
    if (at(P, T_ELIF)) {
        s->as.if_.else_ = parse_if(P);
    } else if (accept(P, T_ELSE)) {
        s->as.if_.else_ = at(P, T_IF) ? parse_if(P) : parse_block(P);
    }
    return s;
}

static Stmt *parse_stmt(Parser *P) {
    const Token *t = cur(P);
    Stmt *s;
    switch (t->kind) {
    case T_LET:
    case T_VAR:
        bump(P);
        s = stmt_new(S_LET, t->pos);
        s->as.let.is_var = t->kind == T_VAR;
        s->as.let.name = ident_or_placeholder(P, "as variable name");
        if (accept(P, T_COLON)) s->as.let.tref = parse_type(P);
        expect(P, T_ASSIGN, "(variables must be initialised)");
        s->as.let.init = parse_expr(P);
        expect(P, T_SEMI, "after variable declaration");
        return s;
    case T_IF: return parse_if(P);
    case T_WHILE:
        bump(P);
        s = stmt_new(S_WHILE, t->pos);
        s->as.while_.cond = parse_header_expr(P);
        s->as.while_.body = parse_block(P);
        return s;
    case T_FOR:
        bump(P);
        s = stmt_new(S_FOR, t->pos);
        s->as.for_.var_pos = cur(P)->pos;
        s->as.for_.var = ident_or_placeholder(P, "as loop variable");
        expect(P, T_IN, "after loop variable");
        s->as.for_.start = parse_header_expr(P);
        expect(P, T_DOTDOT, "in range (for i in start..end)");
        s->as.for_.end = parse_header_expr(P);
        s->as.for_.body = parse_block(P);
        return s;
    case T_BREAK:
    case T_CONTINUE:
        bump(P);
        s = stmt_new(t->kind == T_BREAK ? S_BREAK : S_CONTINUE, t->pos);
        expect(P, T_SEMI, t->kind == T_BREAK ? "after 'break'" : "after 'continue'");
        return s;
    case T_RETURN:
        bump(P);
        s = stmt_new(S_RETURN, t->pos);
        if (!at(P, T_SEMI)) s->as.ret.value = parse_expr(P);
        expect(P, T_SEMI, "after return statement");
        return s;
    case T_LBRACE: return parse_block(P);
    default: break;
    }

    Expr *e = parse_expr(P);
    TokenKind op = cur(P)->kind;
    if (op == T_ASSIGN || op == T_PLUS_ASSIGN || op == T_MINUS_ASSIGN || op == T_STAR_ASSIGN ||
        op == T_SLASH_ASSIGN) {
        s = stmt_new(S_ASSIGN, cur(P)->pos);
        bump(P);
        s->as.assign.op = op;
        s->as.assign.target = e;
        s->as.assign.value = parse_expr(P);
    } else {
        s = stmt_new(S_EXPR, t->pos);
        s->as.expr = e;
    }
    expect(P, T_SEMI, "after statement");
    return s;
}

/* ---------------------------- declarations ---------------------------- */

static FnDecl *parse_fn(Parser *P) {
    FnDecl *fn = xcalloc(1, sizeof *fn);
    fn->pos = bump(P)->pos;
    fn->name = ident_or_placeholder(P, "as function name");
    expect(P, T_LPAREN, "after function name");
    if (!at(P, T_RPAREN)) {
        do {
            if (at(P, T_RPAREN)) break;
            Param prm = {.pos = cur(P)->pos};
            prm.name = ident_or_placeholder(P, "as parameter name");
            expect(P, T_COLON, "after parameter name (parameters need a type)");
            prm.tref = parse_type(P);
            vec_push(&fn->params, prm);
        } while (accept(P, T_COMMA));
    }
    expect(P, T_RPAREN, "to close parameter list");
    if (accept(P, T_ARROW)) fn->ret_ref = parse_type(P);
    fn->body = parse_block(P);
    return fn;
}

static StructDecl *parse_struct(Parser *P) {
    StructDecl *sd = xcalloc(1, sizeof *sd);
    sd->pos = bump(P)->pos;
    sd->name = ident_or_placeholder(P, "as struct name");
    expect(P, T_LBRACE, "to open struct body");
    while (!at(P, T_RBRACE) && !at(P, T_EOF)) {
        Field f = {.pos = cur(P)->pos};
        f.name = ident_or_placeholder(P, "as field name");
        expect(P, T_COLON, "after field name");
        f.tref = parse_type(P);
        vec_push(&sd->fields, f);
        if (!accept(P, T_COMMA)) break;
    }
    expect(P, T_RBRACE, "to close struct body");
    return sd;
}

static ConstDecl *parse_const(Parser *P) {
    ConstDecl *cd = xcalloc(1, sizeof *cd);
    cd->pos = bump(P)->pos;
    cd->name = ident_or_placeholder(P, "as constant name");
    if (accept(P, T_COLON)) cd->tref = parse_type(P);
    expect(P, T_ASSIGN, "in constant declaration");
    cd->init = parse_expr(P);
    expect(P, T_SEMI, "after constant declaration");
    return cd;
}

Program parse(const TokenList *toks) {
    Parser P = {.toks = toks};
    Program prog = {0};
    while (!at(&P, T_EOF)) {
        Decl d;
        size_t before = P.i;
        switch (cur(&P)->kind) {
        case T_FN: d.kind = D_FN; d.as.fn = parse_fn(&P); break;
        case T_STRUCT: d.kind = D_STRUCT; d.as.sd = parse_struct(&P); break;
        case T_CONST: d.kind = D_CONST; d.as.cd = parse_const(&P); break;
        default:
            error_at(&P, cur(&P), "expected 'fn', 'struct' or 'const' at top level, found %s",
                     token_kind_name(cur(&P)->kind));
            synchronize(&P);
            if (P.i == before) P.i++;
            while (!at(&P, T_EOF) && !at(&P, T_FN) && !at(&P, T_STRUCT) && !at(&P, T_CONST)) P.i++;
            P.panic = false;
            continue;
        }
        vec_push(&prog.decls, d);
        if (P.panic) synchronize(&P);
    }
    return prog;
}

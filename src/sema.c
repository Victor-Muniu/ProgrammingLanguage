/*
 * Semantic analysis.
 *
 *   pass 1  collect struct names            (types may be used before declared)
 *   pass 2  resolve struct field types, reject infinitely-sized structs
 *   pass 3  collect function signatures     (functions may be called before declared)
 *   pass 4  check constants in order        (no forward references, no user calls)
 *   pass 5  check function bodies           (types, mutability, control flow)
 *
 * Expressions are checked bidirectionally: an optional expected type flows
 * down (used for `[]` and int->num widening of literals) while the
 * synthesised type flows up. Literal-only arithmetic is folded in place.
 */
#include "sema.h"

#include <math.h>

typedef struct Scope {
    struct Scope *parent;
    VEC(Symbol *) syms;
} Scope;

typedef struct {
    Module m;
    Scope *scope;
    FnDecl *fn;
    int loop_depth;
    int const_ctx; /* index of constant being initialised, or -1 */
    int uniq;
    Program *prog;
} Sema;

/* ---------------------------- builtins ---------------------------- */

static const struct {
    const char *name;
    Builtin id;
} builtins[] = {
    {"print", B_PRINT},   {"write", B_WRITE},     {"str", B_STR},         {"money", B_MONEY},
    {"fmt", B_FMT},       {"lpad", B_LPAD},       {"rpad", B_RPAD},       {"min", B_MIN},
    {"max", B_MAX},       {"abs", B_ABS},         {"floor", B_FLOOR},     {"ceil", B_CEIL},
    {"round", B_ROUND},   {"pow", B_POW},         {"sqrt", B_SQRT},       {"to_int", B_TO_INT},
    {"to_num", B_TO_NUM}, {"len", B_LEN},         {"push", B_PUSH},       {"arg_count", B_ARG_COUNT},
    {"arg_num", B_ARG_NUM}, {"arg_str", B_ARG_STR}, {"assert", B_ASSERT}, {"exit", B_EXIT},
};

static Builtin find_builtin(const char *name) {
    for (size_t i = 0; i < sizeof builtins / sizeof *builtins; i++)
        if (!strcmp(builtins[i].name, name)) return builtins[i].id;
    return B_NONE;
}

static bool is_primitive_name(const char *n) {
    return !strcmp(n, "int") || !strcmp(n, "num") || !strcmp(n, "bool") || !strcmp(n, "str") ||
           !strcmp(n, "void");
}

/* ---------------------------- scopes ---------------------------- */

static void scope_push(Sema *S) {
    Scope *sc = xcalloc(1, sizeof *sc);
    sc->parent = S->scope;
    S->scope = sc;
}

static void scope_pop(Sema *S) {
    Scope *sc = S->scope;
    for (size_t i = 0; i < sc->syms.len; i++) {
        Symbol *sym = sc->syms.items[i];
        if (!sym->used && sym->name[0] != '_' && (sym->kind == SYM_LOCAL || sym->kind == SYM_PARAM))
            diag_warning(sym->pos, "%s '%s' is never read (prefix with '_' to silence)",
                         sym->kind == SYM_PARAM ? "parameter" : "variable", sym->name);
    }
    S->scope = sc->parent;
    free(sc->syms.items);
    free(sc);
}

static Symbol *scope_lookup(Sema *S, const char *name) {
    for (Scope *sc = S->scope; sc; sc = sc->parent)
        for (size_t i = sc->syms.len; i-- > 0;)
            if (!strcmp(sc->syms.items[i]->name, name)) return sc->syms.items[i];
    return NULL;
}

static Symbol *declare(Sema *S, SymbolKind kind, const char *name, Type *ty, Pos pos, bool mut) {
    for (size_t i = 0; i < S->scope->syms.len; i++) {
        Symbol *prev = S->scope->syms.items[i];
        if (!strcmp(prev->name, name)) {
            diag_error(pos, "'%s' is already declared in this scope", name);
            diag_note(prev->pos, "previous declaration of '%s' is here", name);
            break;
        }
    }
    Symbol *sym = xcalloc(1, sizeof *sym);
    sym->kind = kind;
    sym->name = xstrdup(name);
    sym->type = ty;
    sym->pos = pos;
    sym->mutable_ = mut;
    StrBuf sb = {0};
    if (kind == SYM_CONST)
        sb_printf(&sb, "kc_%s", name);
    else
        sb_printf(&sb, "kv_%s_%d", name, S->uniq++); /* unique: C shadowing differs from ours */
    sym->cname = sb_take(&sb);
    vec_push(&S->scope->syms, sym);
    return sym;
}

/* ---------------------------- lookups ---------------------------- */

static StructDecl *find_struct(Sema *S, const char *name) {
    for (size_t i = 0; i < S->m.structs.len; i++)
        if (!strcmp(S->m.structs.items[i]->name, name)) return S->m.structs.items[i];
    return NULL;
}

static FnDecl *find_fn(Sema *S, const char *name) {
    for (size_t i = 0; i < S->m.fns.len; i++)
        if (!strcmp(S->m.fns.items[i]->name, name)) return S->m.fns.items[i];
    return NULL;
}

static Type *resolve_type(Sema *S, TypeRef *t) {
    if (!t) return ty_void;
    if (!t->name) {
        Type *elem = resolve_type(S, t->elem);
        if (elem == ty_error) return ty_error;
        if (elem == ty_void) {
            diag_error(t->pos, "arrays of 'void' are not allowed");
            return ty_error;
        }
        return type_array_of(elem);
    }
    if (!strcmp(t->name, "int")) return ty_int;
    if (!strcmp(t->name, "num")) return ty_num;
    if (!strcmp(t->name, "bool")) return ty_bool;
    if (!strcmp(t->name, "str")) return ty_str;
    if (!strcmp(t->name, "void")) return ty_void;
    StructDecl *sd = find_struct(S, t->name);
    if (sd) return sd->type;
    diag_error(t->pos, "unknown type '%s'", t->name);
    return ty_error;
}

/* ---------------------------- type relations ---------------------------- */

/* Can a value of type `src` be stored where `dst` is expected? */
static bool assignable(Type *dst, Type *src) {
    if (dst == ty_error || src == ty_error) return true; /* avoid cascades */
    if (dst == src) return true;
    return dst == ty_num && src == ty_int; /* implicit, lossless widening */
}

static bool require(Type *dst, Expr *e, const char *what) {
    if (assignable(dst, e->type)) {
        if (dst == ty_num && e->kind == E_INT) { /* widen literal in place */
            e->kind = E_NUM;
            e->as.fval = (double)e->as.ival;
            e->type = ty_num;
        }
        return true;
    }
    diag_error(e->pos, "mismatched types: %s expects '%s', found '%s'", what, type_name(dst),
               type_name(e->type));
    return false;
}

/* ---------------------------- expressions ---------------------------- */

static Type *check_expr(Sema *S, Expr *e, Type *expected);

static bool is_lit(const Expr *e) { return e->kind == E_INT || e->kind == E_NUM; }
static double lit_num(const Expr *e) { return e->kind == E_INT ? (double)e->as.ival : e->as.fval; }

static void fold_binary(Expr *e) {
    Expr *l = e->as.binary.lhs, *r = e->as.binary.rhs;
    TokenKind op = e->as.binary.op;
    if (l->kind == E_BOOL && r->kind == E_BOOL && (op == T_AND || op == T_OR)) {
        bool v = op == T_AND ? l->as.bval && r->as.bval : l->as.bval || r->as.bval;
        e->kind = E_BOOL;
        e->as.bval = v;
        return;
    }
    if (!is_lit(l) || !is_lit(r)) return;
    if (e->type == ty_int) {
        int64_t a = l->as.ival, b = r->as.ival, v;
        bool ovf;
        switch (op) {
        case T_PLUS: ovf = __builtin_add_overflow(a, b, &v); break;
        case T_MINUS: ovf = __builtin_sub_overflow(a, b, &v); break;
        case T_STAR: ovf = __builtin_mul_overflow(a, b, &v); break;
        case T_SLASH:
        case T_PERCENT:
            if (b == 0) {
                diag_error(e->pos, "division by zero in constant expression");
                return;
            }
            if (a == INT64_MIN && b == -1) return; /* left to the runtime check */
            v = op == T_SLASH ? a / b : a % b;
            ovf = false;
            break;
        default: return;
        }
        if (ovf) {
            diag_error(e->pos, "integer overflow in constant expression");
            return;
        }
        e->kind = E_INT;
        e->as.ival = v;
    } else if (e->type == ty_num) {
        double a = lit_num(l), b = lit_num(r), v;
        switch (op) {
        case T_PLUS: v = a + b; break;
        case T_MINUS: v = a - b; break;
        case T_STAR: v = a * b; break;
        case T_SLASH: v = a / b; break;
        default: return;
        }
        e->kind = E_NUM;
        e->as.fval = v;
    } else if (e->type == ty_bool) {
        double a = lit_num(l), b = lit_num(r);
        bool v;
        switch (op) {
        case T_LT: v = a < b; break;
        case T_LE: v = a <= b; break;
        case T_GT: v = a > b; break;
        case T_GE: v = a >= b; break;
        case T_EQ: v = a == b; break;
        case T_NE: v = a != b; break;
        default: return;
        }
        e->kind = E_BOOL;
        e->as.bval = v;
    }
}

static Type *check_binary(Sema *S, Expr *e) {
    TokenKind op = e->as.binary.op;
    Type *l = check_expr(S, e->as.binary.lhs, NULL);
    Type *r = check_expr(S, e->as.binary.rhs, NULL);
    if (l == ty_error || r == ty_error) return ty_error;
    const char *ops = token_kind_name(op);

    switch (op) {
    case T_AND:
    case T_OR:
        if (l != ty_bool || r != ty_bool) goto bad;
        return ty_bool;
    case T_PLUS:
        if (l == ty_str && r == ty_str) return ty_str;
        if (l == ty_str || r == ty_str) {
            diag_error(e->pos, "cannot add '%s' and '%s'; convert with str(...) first", type_name(l),
                       type_name(r));
            return ty_error;
        }
        /* fallthrough */
    case T_MINUS:
    case T_STAR:
    case T_SLASH:
        if (!type_is_numeric(l) || !type_is_numeric(r)) goto bad;
        return (l == ty_int && r == ty_int) ? ty_int : ty_num;
    case T_PERCENT:
        if (l != ty_int || r != ty_int) goto bad;
        return ty_int;
    case T_LT:
    case T_LE:
    case T_GT:
    case T_GE:
        if (type_is_numeric(l) && type_is_numeric(r)) return ty_bool;
        if (l == ty_str && r == ty_str) return ty_bool;
        goto bad;
    case T_EQ:
    case T_NE:
        if (type_is_numeric(l) && type_is_numeric(r)) return ty_bool;
        if (l == r && (l == ty_bool || l == ty_str)) return ty_bool;
        goto bad;
    default: break;
    }
bad:
    diag_error(e->pos, "operator %s cannot be applied to '%s' and '%s'", ops, type_name(l), type_name(r));
    return ty_error;
}

static bool argc_is(Expr *e, size_t lo, size_t hi) {
    size_t n = e->as.call.args.len;
    if (n >= lo && n <= hi) return true;
    if (lo == hi)
        diag_error(e->pos, "'%s' takes %zu argument%s, %zu given", e->as.call.name, lo, lo == 1 ? "" : "s", n);
    else
        diag_error(e->pos, "'%s' takes %zu to %zu arguments, %zu given", e->as.call.name, lo, hi, n);
    return false;
}

#define ARG(i) (e->as.call.args.items[i])

static Type *check_arg(Sema *S, Expr *e, size_t i, Type *want) {
    Type *t = check_expr(S, ARG(i), want);
    if (want && t != ty_error) {
        StrBuf sb = {0};
        sb_printf(&sb, "argument %zu of '%s'", i + 1, e->as.call.name);
        char *what = sb_take(&sb);
        if (!require(want, ARG(i), what)) t = ty_error;
        free(what);
    }
    return t;
}

static Type *numeric_arg(Sema *S, Expr *e, size_t i) {
    Type *t = check_expr(S, ARG(i), NULL);
    if (t != ty_error && !type_is_numeric(t)) {
        diag_error(ARG(i)->pos, "'%s' expects a number, found '%s'", e->as.call.name, type_name(t));
        return ty_error;
    }
    return t;
}

static Type *check_builtin(Sema *S, Expr *e) {
    switch (e->as.call.builtin) {
    case B_PRINT:
    case B_WRITE:
        for (size_t i = 0; i < e->as.call.args.len; i++) {
            Type *t = check_expr(S, ARG(i), NULL);
            if (t != ty_error && !type_is_scalar(t))
                diag_error(ARG(i)->pos, "cannot print a value of type '%s'", type_name(t));
        }
        return ty_void;
    case B_STR: {
        if (!argc_is(e, 1, 1)) return ty_str;
        Type *t = check_expr(S, ARG(0), NULL);
        if (t != ty_error && !type_is_scalar(t))
            diag_error(ARG(0)->pos, "cannot convert '%s' to str", type_name(t));
        return ty_str;
    }
    case B_MONEY:
        if (argc_is(e, 1, 1)) numeric_arg(S, e, 0);
        return ty_str;
    case B_FMT:
        if (argc_is(e, 2, 2)) numeric_arg(S, e, 0), check_arg(S, e, 1, ty_int);
        return ty_str;
    case B_LPAD:
    case B_RPAD:
        if (argc_is(e, 2, 2)) check_arg(S, e, 0, ty_str), check_arg(S, e, 1, ty_int);
        return ty_str;
    case B_MIN:
    case B_MAX: {
        if (!argc_is(e, 2, 2)) return ty_num;
        Type *a = numeric_arg(S, e, 0), *b = numeric_arg(S, e, 1);
        if (a == ty_error || b == ty_error) return ty_error;
        return a == ty_int && b == ty_int ? ty_int : ty_num;
    }
    case B_ABS:
        return argc_is(e, 1, 1) ? numeric_arg(S, e, 0) : ty_num;
    case B_FLOOR:
    case B_CEIL:
    case B_SQRT:
        if (argc_is(e, 1, 1)) numeric_arg(S, e, 0);
        return ty_num;
    case B_ROUND:
        if (argc_is(e, 1, 2)) {
            numeric_arg(S, e, 0);
            if (e->as.call.args.len == 2) check_arg(S, e, 1, ty_int);
        }
        return ty_num;
    case B_POW:
        if (argc_is(e, 2, 2)) numeric_arg(S, e, 0), numeric_arg(S, e, 1);
        return ty_num;
    case B_TO_INT:
        if (argc_is(e, 1, 1)) numeric_arg(S, e, 0);
        return ty_int;
    case B_TO_NUM:
        if (argc_is(e, 1, 1)) numeric_arg(S, e, 0);
        return ty_num;
    case B_LEN: {
        if (!argc_is(e, 1, 1)) return ty_int;
        Type *t = check_expr(S, ARG(0), NULL);
        if (t != ty_error && t != ty_str && t->kind != TY_ARRAY)
            diag_error(ARG(0)->pos, "len() expects an array or str, found '%s'", type_name(t));
        return ty_int;
    }
    case B_PUSH: {
        if (!argc_is(e, 2, 2)) return ty_void;
        Type *t = check_expr(S, ARG(0), NULL);
        if (t == ty_error) return ty_void;
        if (t->kind != TY_ARRAY) {
            diag_error(ARG(0)->pos, "push() expects an array, found '%s'", type_name(t));
            return ty_void;
        }
        check_arg(S, e, 1, t->elem);
        return ty_void;
    }
    case B_ARG_COUNT:
        argc_is(e, 0, 0);
        return ty_int;
    case B_ARG_NUM:
        if (argc_is(e, 2, 2)) check_arg(S, e, 0, ty_int), check_arg(S, e, 1, ty_num);
        return ty_num;
    case B_ARG_STR:
        if (argc_is(e, 2, 2)) check_arg(S, e, 0, ty_int), check_arg(S, e, 1, ty_str);
        return ty_str;
    case B_ASSERT:
        if (argc_is(e, 2, 2)) check_arg(S, e, 0, ty_bool), check_arg(S, e, 1, ty_str);
        return ty_void;
    case B_EXIT:
        if (argc_is(e, 1, 1)) check_arg(S, e, 0, ty_int);
        return ty_void;
    case B_NONE: break;
    }
    return ty_error;
}
#undef ARG

static Type *check_call(Sema *S, Expr *e) {
    const char *name = e->as.call.name;
    Builtin b = find_builtin(name);
    if (b != B_NONE) {
        e->as.call.builtin = b;
        return check_builtin(S, e);
    }
    FnDecl *fn = find_fn(S, name);
    if (!fn) {
        diag_error(e->pos, "call to undefined function '%s'", name);
        for (size_t i = 0; i < e->as.call.args.len; i++) check_expr(S, e->as.call.args.items[i], NULL);
        return ty_error;
    }
    if (S->const_ctx >= 0) {
        diag_error(e->pos, "constant initialisers may only call builtin functions, not '%s'", name);
        return ty_error;
    }
    fn->used = true;
    e->as.call.fn = fn;
    size_t want = fn->params.len, got = e->as.call.args.len;
    if (want != got) {
        diag_error(e->pos, "'%s' takes %zu argument%s, %zu given", name, want, want == 1 ? "" : "s", got);
        diag_note(fn->pos, "'%s' is declared here", name);
    }
    for (size_t i = 0; i < got; i++) {
        Expr *arg = e->as.call.args.items[i];
        Type *pt = i < want ? fn->params.items[i].type : NULL;
        check_expr(S, arg, pt);
        if (pt && arg->type != ty_error) {
            StrBuf sb = {0};
            sb_printf(&sb, "parameter '%s' of '%s'", fn->params.items[i].name, name);
            char *what = sb_take(&sb);
            require(pt, arg, what);
            free(what);
        }
    }
    return fn->ret;
}

static Type *check_array_lit(Sema *S, Expr *e, Type *expected) {
    ExprList *el = &e->as.array.elems;
    Type *elem = expected && expected->kind == TY_ARRAY ? expected->elem : NULL;
    if (el->len == 0) {
        if (!elem) {
            diag_error(e->pos, "cannot infer the type of an empty array literal; add a type annotation");
            return ty_error;
        }
        return expected;
    }
    if (!elem) { /* infer: first element's type, widened to num if any element is num */
        for (size_t i = 0; i < el->len; i++) {
            Type *t = check_expr(S, el->items[i], NULL);
            if (t == ty_error) return ty_error;
            if (!elem || (elem == ty_int && t == ty_num)) elem = t;
        }
        if (elem == ty_void) {
            diag_error(e->pos, "array elements cannot be 'void'");
            return ty_error;
        }
    } else {
        for (size_t i = 0; i < el->len; i++) check_expr(S, el->items[i], elem);
    }
    for (size_t i = 0; i < el->len; i++) require(elem, el->items[i], "array element");
    return type_array_of(elem);
}

static Type *check_struct_lit(Sema *S, Expr *e) {
    StructDecl *sd = find_struct(S, e->as.slit.name);
    if (!sd) {
        diag_error(e->pos, "unknown struct '%s'", e->as.slit.name);
        for (size_t i = 0; i < e->as.slit.inits.len; i++) check_expr(S, e->as.slit.inits.items[i].value, NULL);
        return ty_error;
    }
    e->as.slit.sd = sd;
    e->as.slit.ordered = xcalloc(sd->fields.len, sizeof(Expr *));
    for (size_t i = 0; i < e->as.slit.inits.len; i++) {
        FieldInit *fi = &e->as.slit.inits.items[i];
        size_t f = 0;
        while (f < sd->fields.len && strcmp(sd->fields.items[f].name, fi->name)) f++;
        if (f == sd->fields.len) {
            diag_error(fi->pos, "struct '%s' has no field named '%s'", sd->name, fi->name);
            check_expr(S, fi->value, NULL);
            continue;
        }
        if (e->as.slit.ordered[f]) diag_error(fi->pos, "field '%s' initialised more than once", fi->name);
        e->as.slit.ordered[f] = fi->value;
        Type *ft = sd->fields.items[f].type;
        check_expr(S, fi->value, ft);
        require(ft, fi->value, "struct field");
    }
    for (size_t f = 0; f < sd->fields.len; f++)
        if (!e->as.slit.ordered[f])
            diag_error(e->pos, "missing field '%s' in '%s' literal", sd->fields.items[f].name, sd->name);
    return sd->type;
}

static bool later_const(Sema *S, const char *name) {
    for (size_t i = 0; i < S->prog->decls.len; i++) {
        Decl *d = &S->prog->decls.items[i];
        if (d->kind == D_CONST && !d->as.cd->sym && !strcmp(d->as.cd->name, name)) return true;
    }
    return false;
}

/* The variable a place expression writes to, if the write does not go
 * through an array (writing into an array element is a read of the array). */
static Expr *place_root(Expr *e) {
    while (e->kind == E_FIELD) e = e->as.field.base;
    return e->kind == E_IDENT ? e : NULL;
}

static Type *check_expr_inner(Sema *S, Expr *e, Type *expected) {
    switch (e->kind) {
    case E_INT: return ty_int;
    case E_NUM: return ty_num;
    case E_STR: return ty_str;
    case E_BOOL: return ty_bool;
    case E_IDENT: {
        Symbol *sym = scope_lookup(S, e->as.ident.name);
        if (!sym) {
            if (S->const_ctx >= 0 && later_const(S, e->as.ident.name))
                diag_error(e->pos, "constant '%s' is used before it is initialised", e->as.ident.name);
            else if (find_fn(S, e->as.ident.name) || find_builtin(e->as.ident.name))
                diag_error(e->pos, "'%s' is a function; functions are not values (did you mean '%s(...)'?)",
                           e->as.ident.name, e->as.ident.name);
            else
                diag_error(e->pos, "use of undeclared identifier '%s'", e->as.ident.name);
            return ty_error;
        }
        if (sym->kind == SYM_CONST && S->const_ctx >= 0 && sym->const_index >= S->const_ctx) {
            diag_error(e->pos, "constant '%s' is used before it is initialised", sym->name);
            return ty_error;
        }
        sym->used = true;
        e->as.ident.sym = sym;
        return sym->type;
    }
    case E_UNARY: {
        Type *t = check_expr(S, e->as.unary.operand, expected);
        if (t == ty_error) return t;
        Expr *o = e->as.unary.operand;
        if (e->as.unary.op == T_NOT) {
            if (t != ty_bool) {
                diag_error(e->pos, "'not' expects 'bool', found '%s'", type_name(t));
                return ty_error;
            }
            if (o->kind == E_BOOL) *e = (Expr){.kind = E_BOOL, .pos = e->pos, .as.bval = !o->as.bval};
            return ty_bool;
        }
        if (!type_is_numeric(t)) {
            diag_error(e->pos, "unary '-' expects a number, found '%s'", type_name(t));
            return ty_error;
        }
        if (o->kind == E_NUM) *e = (Expr){.kind = E_NUM, .pos = e->pos, .as.fval = -o->as.fval};
        else if (o->kind == E_INT && o->as.ival != INT64_MIN)
            *e = (Expr){.kind = E_INT, .pos = e->pos, .as.ival = -o->as.ival};
        return t;
    }
    case E_BINARY: {
        Type *t = check_binary(S, e);
        e->type = t;
        if (t != ty_error) fold_binary(e);
        return t;
    }
    case E_CALL: return check_call(S, e);
    case E_INDEX: {
        Type *bt = check_expr(S, e->as.index.base, NULL);
        Type *it = check_expr(S, e->as.index.index, ty_int);
        if (it != ty_error && it != ty_int)
            diag_error(e->as.index.index->pos, "array index must be 'int', found '%s'", type_name(it));
        if (bt == ty_error) return ty_error;
        if (bt->kind != TY_ARRAY) {
            diag_error(e->pos, "cannot index into a value of type '%s'", type_name(bt));
            return ty_error;
        }
        return bt->elem;
    }
    case E_FIELD: {
        Type *bt = check_expr(S, e->as.field.base, NULL);
        if (bt == ty_error) return ty_error;
        if (bt->kind != TY_STRUCT) {
            diag_error(e->pos, "type '%s' has no fields", type_name(bt));
            return ty_error;
        }
        StructDecl *sd = bt->sd;
        for (size_t f = 0; f < sd->fields.len; f++) {
            if (!strcmp(sd->fields.items[f].name, e->as.field.name)) {
                e->as.field.field_index = (int)f;
                return sd->fields.items[f].type;
            }
        }
        diag_error(e->pos, "struct '%s' has no field named '%s'", sd->name, e->as.field.name);
        return ty_error;
    }
    case E_ARRAY: return check_array_lit(S, e, expected);
    case E_STRUCT_LIT: return check_struct_lit(S, e);
    }
    return ty_error;
}

static Type *check_expr(Sema *S, Expr *e, Type *expected) {
    Type *t = check_expr_inner(S, e, expected);
    e->type = t;
    return t;
}

/* An assignable place must be rooted in a `var`, except through an array
 * index: arrays are reference types, so `let xs = [..]; xs[0] = 1;` is fine. */
static bool check_place(Sema *S, Expr *e) {
    switch (e->kind) {
    case E_IDENT: {
        Symbol *sym = e->as.ident.sym;
        if (!sym) return false;
        if (sym->kind == SYM_CONST) {
            diag_error(e->pos, "cannot assign to constant '%s'", sym->name);
            return false;
        }
        if (!sym->mutable_) {
            diag_error(e->pos, "cannot assign to '%s': it is immutable", sym->name);
            if (sym->kind == SYM_LOCAL) diag_note(sym->pos, "declare it with 'var' to make it mutable");
            return false;
        }
        return true;
    }
    case E_FIELD: return check_place(S, e->as.field.base);
    case E_INDEX: return true;
    default:
        diag_error(e->pos, "invalid assignment target");
        return false;
    }
}

/* ---------------------------- statements ---------------------------- */

static void check_stmt(Sema *S, Stmt *s);

static void check_block(Sema *S, Stmt *b) {
    scope_push(S);
    bool dead = false;
    for (size_t i = 0; i < b->as.block.stmts.len; i++) {
        Stmt *st = b->as.block.stmts.items[i];
        if (dead) {
            diag_warning(st->pos, "unreachable code");
            dead = false; /* warn once per block */
        }
        check_stmt(S, st);
        if (st->kind == S_RETURN || st->kind == S_BREAK || st->kind == S_CONTINUE) dead = true;
    }
    scope_pop(S);
}

static void check_cond(Sema *S, Expr *cond, const char *ctx) {
    Type *t = check_expr(S, cond, ty_bool);
    if (t != ty_error && t != ty_bool)
        diag_error(cond->pos, "%s condition must be 'bool', found '%s'", ctx, type_name(t));
}

static void check_stmt(Sema *S, Stmt *s) {
    switch (s->kind) {
    case S_LET: {
        Type *declared = s->as.let.tref ? resolve_type(S, s->as.let.tref) : NULL;
        Type *t = check_expr(S, s->as.let.init, declared);
        if (declared) {
            if (declared == ty_void) diag_error(s->pos, "variables cannot have type 'void'");
            require(declared, s->as.let.init, "variable declaration");
            t = declared;
        } else if (t == ty_void) {
            diag_error(s->as.let.init->pos, "cannot bind the result of a function that returns nothing");
            t = ty_error;
        }
        /* declared after checking the initialiser: `let x = x + 1;` sees the outer x */
        s->as.let.sym = declare(S, SYM_LOCAL, s->as.let.name, t, s->pos, s->as.let.is_var);
        break;
    }
    case S_ASSIGN: {
        Expr *root = place_root(s->as.assign.target);
        Symbol *rs = root ? scope_lookup(S, root->as.ident.name) : NULL;
        bool was_used = rs && rs->used;
        Type *tt = check_expr(S, s->as.assign.target, NULL);
        if (rs && s->as.assign.op == T_ASSIGN) rs->used = was_used; /* `x = v` does not read x */
        Type *vt = check_expr(S, s->as.assign.value, tt);
        if (tt == ty_error || vt == ty_error) break;
        if (!check_place(S, s->as.assign.target)) break;
        TokenKind op = s->as.assign.op;
        if (op == T_ASSIGN) {
            require(tt, s->as.assign.value, "assignment");
        } else if (op == T_PLUS_ASSIGN && tt == ty_str) {
            require(ty_str, s->as.assign.value, "string append");
        } else if (!type_is_numeric(tt) || !type_is_numeric(vt)) {
            diag_error(s->pos, "operator %s cannot be applied to '%s' and '%s'", token_kind_name(op),
                       type_name(tt), type_name(vt));
        } else if (tt == ty_int && vt == ty_num) {
            diag_error(s->pos, "operator %s would store a 'num' into an 'int'; use to_int(...)",
                       token_kind_name(op));
        }
        break;
    }
    case S_EXPR: {
        Expr *e = s->as.expr;
        check_expr(S, e, NULL);
        if (e->kind != E_CALL && e->type != ty_error) diag_warning(s->pos, "expression result is unused");
        break;
    }
    case S_IF:
        check_cond(S, s->as.if_.cond, "'if'");
        check_stmt(S, s->as.if_.then_);
        if (s->as.if_.else_) check_stmt(S, s->as.if_.else_);
        break;
    case S_WHILE:
        check_cond(S, s->as.while_.cond, "'while'");
        S->loop_depth++;
        check_stmt(S, s->as.while_.body);
        S->loop_depth--;
        break;
    case S_FOR: {
        Type *a = check_expr(S, s->as.for_.start, ty_int);
        Type *b = check_expr(S, s->as.for_.end, ty_int);
        if (a != ty_error && a != ty_int)
            diag_error(s->as.for_.start->pos, "range start must be 'int', found '%s'", type_name(a));
        if (b != ty_error && b != ty_int)
            diag_error(s->as.for_.end->pos, "range end must be 'int', found '%s'", type_name(b));
        scope_push(S);
        s->as.for_.sym = declare(S, SYM_LOOP, s->as.for_.var, ty_int, s->as.for_.var_pos, false);
        S->loop_depth++;
        check_stmt(S, s->as.for_.body);
        S->loop_depth--;
        scope_pop(S);
        break;
    }
    case S_BREAK:
    case S_CONTINUE:
        if (S->loop_depth == 0)
            diag_error(s->pos, "'%s' outside of a loop", s->kind == S_BREAK ? "break" : "continue");
        break;
    case S_RETURN: {
        Type *want = S->fn->ret;
        Expr *v = s->as.ret.value;
        if (v) {
            check_expr(S, v, want);
            if (want == ty_void)
                diag_error(v->pos, "function '%s' does not return a value", S->fn->name);
            else
                require(want, v, "return value");
        } else if (want != ty_void) {
            diag_error(s->pos, "function '%s' must return a value of type '%s'", S->fn->name, type_name(want));
        }
        break;
    }
    case S_BLOCK: check_block(S, s); break;
    }
}

/* Does every path through `s` end in a `return`? */
static bool always_returns(const Stmt *s) {
    switch (s->kind) {
    case S_RETURN: return true;
    case S_BLOCK:
        for (size_t i = 0; i < s->as.block.stmts.len; i++)
            if (always_returns(s->as.block.stmts.items[i])) return true;
        return false;
    case S_IF:
        return s->as.if_.else_ && always_returns(s->as.if_.then_) && always_returns(s->as.if_.else_);
    case S_WHILE: /* `while true { ... }` without break never falls through */
        return s->as.while_.cond->kind == E_BOOL && s->as.while_.cond->as.bval;
    default: return false;
    }
}

/* ---------------------------- declarations ---------------------------- */

static bool struct_has_cycle(StructDecl *sd) {
    if (sd->visit == 1) return true;
    if (sd->visit == 2) return false;
    sd->visit = 1;
    for (size_t f = 0; f < sd->fields.len; f++) {
        Type *t = sd->fields.items[f].type;
        if (t->kind == TY_STRUCT && struct_has_cycle(t->sd)) return true;
    }
    sd->visit = 2;
    return false;
}

Module sema_check(Program *prog) {
    Sema S = {.const_ctx = -1, .prog = prog};
    scope_push(&S); /* global scope: constants */

    for (size_t i = 0; i < prog->decls.len; i++) {
        Decl *d = &prog->decls.items[i];
        if (d->kind != D_STRUCT) continue;
        StructDecl *sd = d->as.sd;
        StructDecl *prev = find_struct(&S, sd->name);
        if (prev) {
            diag_error(sd->pos, "struct '%s' is defined more than once", sd->name);
            diag_note(prev->pos, "first definition is here");
            continue;
        }
        if (is_primitive_name(sd->name)) {
            diag_error(sd->pos, "'%s' is a built-in type name", sd->name);
            continue;
        }
        sd->type = type_struct_new(sd);
        vec_push(&S.m.structs, sd);
    }

    for (size_t i = 0; i < S.m.structs.len; i++) {
        StructDecl *sd = S.m.structs.items[i];
        for (size_t f = 0; f < sd->fields.len; f++) {
            Field *fd = &sd->fields.items[f];
            for (size_t g = 0; g < f; g++)
                if (!strcmp(sd->fields.items[g].name, fd->name))
                    diag_error(fd->pos, "duplicate field '%s' in struct '%s'", fd->name, sd->name);
            fd->type = resolve_type(&S, fd->tref);
            if (fd->type == ty_void) diag_error(fd->pos, "struct fields cannot be 'void'");
        }
    }
    for (size_t i = 0; i < S.m.structs.len; i++) {
        for (size_t j = 0; j < S.m.structs.len; j++) S.m.structs.items[j]->visit = 0;
        StructDecl *sd = S.m.structs.items[i];
        if (struct_has_cycle(sd))
            diag_error(sd->pos, "struct '%s' contains itself by value and would have infinite size "
                                "(use an array field to hold nested values)", sd->name);
    }
    for (size_t j = 0; j < S.m.structs.len; j++) S.m.structs.items[j]->visit = 0;

    for (size_t i = 0; i < prog->decls.len; i++) {
        Decl *d = &prog->decls.items[i];
        if (d->kind != D_FN) continue;
        FnDecl *fn = d->as.fn;
        if (find_builtin(fn->name)) {
            diag_error(fn->pos, "'%s' is a builtin function and cannot be redefined", fn->name);
            continue;
        }
        FnDecl *prev = find_fn(&S, fn->name);
        if (prev) {
            diag_error(fn->pos, "function '%s' is defined more than once", fn->name);
            diag_note(prev->pos, "first definition is here");
            continue;
        }
        fn->ret = resolve_type(&S, fn->ret_ref);
        for (size_t p = 0; p < fn->params.len; p++) {
            Param *prm = &fn->params.items[p];
            prm->type = resolve_type(&S, prm->tref);
            if (prm->type == ty_void) {
                diag_error(prm->pos, "parameters cannot have type 'void'");
                prm->type = ty_error;
            }
        }
        vec_push(&S.m.fns, fn);
        if (!strcmp(fn->name, "main")) S.m.main_fn = fn;
    }

    int const_index = 0;
    for (size_t i = 0; i < prog->decls.len; i++) {
        Decl *d = &prog->decls.items[i];
        if (d->kind != D_CONST) continue;
        ConstDecl *cd = d->as.cd;
        Type *declared = cd->tref ? resolve_type(&S, cd->tref) : NULL;
        S.const_ctx = const_index;
        Type *t = check_expr(&S, cd->init, declared);
        S.const_ctx = -1;
        if (declared) {
            require(declared, cd->init, "constant declaration");
            t = declared;
        }
        if (t == ty_void) {
            diag_error(cd->pos, "constants cannot have type 'void'");
            t = ty_error;
        }
        cd->sym = declare(&S, SYM_CONST, cd->name, t, cd->pos, false);
        cd->sym->const_index = const_index++;
        cd->sym->used = true;
        vec_push(&S.m.consts, cd);
    }

    for (size_t i = 0; i < S.m.fns.len; i++) {
        FnDecl *fn = S.m.fns.items[i];
        S.fn = fn;
        scope_push(&S);
        for (size_t p = 0; p < fn->params.len; p++) {
            Param *prm = &fn->params.items[p];
            Type *pt = prm->type;
            /* parameters are mutable locals, like in C: callers are unaffected */
            prm->sym = declare(&S, SYM_PARAM, prm->name, pt, prm->pos, true);
        }
        check_block(&S, fn->body);
        if (fn->ret != ty_void && fn->ret != ty_error && !always_returns(fn->body))
            diag_error(fn->pos, "function '%s' may finish without returning a '%s'", fn->name,
                       type_name(fn->ret));
        scope_pop(&S);
    }

    if (!S.m.main_fn) {
        diag_error((Pos){1, 1}, "program has no entry point: define 'fn main() { ... }'");
    } else {
        FnDecl *m = S.m.main_fn;
        if (m->params.len) diag_error(m->pos, "'main' takes no parameters; use arg_num()/arg_str() instead");
        if (m->ret != ty_void && m->ret != ty_int)
            diag_error(m->pos, "'main' must return nothing or 'int' (the exit status)");
        m->used = true;
    }
    for (size_t i = 0; i < S.m.fns.len; i++)
        if (!S.m.fns.items[i]->used && S.m.fns.items[i]->name[0] != '_')
            diag_warning(S.m.fns.items[i]->pos, "function '%s' is never called", S.m.fns.items[i]->name);

    S.scope = NULL; /* global scope's symbols are owned by ConstDecls */
    return S.m;
}

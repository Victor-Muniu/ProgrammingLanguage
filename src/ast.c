#include "ast.h"

/* ============================ types ============================ */

static Type t_error = {TY_ERROR, 0, 0, 0}, t_void = {TY_VOID, 1, 0, 0}, t_int = {TY_INT, 2, 0, 0},
            t_num = {TY_NUM, 3, 0, 0}, t_bool = {TY_BOOL, 4, 0, 0}, t_str = {TY_STR, 5, 0, 0};

Type *ty_error = &t_error, *ty_void = &t_void, *ty_int = &t_int, *ty_num = &t_num, *ty_bool = &t_bool,
     *ty_str = &t_str;

static TypeList g_composites;
static int g_next_type_id = 16;

void types_init(void) { g_composites.len = 0; }

const TypeList *types_all(void) { return &g_composites; }

Type *type_array_of(Type *elem) {
    for (size_t i = 0; i < g_composites.len; i++) {
        Type *t = g_composites.items[i];
        if (t->kind == TY_ARRAY && t->elem == elem) return t;
    }
    Type *t = xcalloc(1, sizeof *t);
    t->kind = TY_ARRAY;
    t->elem = elem;
    t->id = g_next_type_id++;
    vec_push(&g_composites, t);
    return t;
}

Type *type_struct_new(StructDecl *sd) {
    Type *t = xcalloc(1, sizeof *t);
    t->kind = TY_STRUCT;
    t->sd = sd;
    t->id = g_next_type_id++;
    vec_push(&g_composites, t);
    return t;
}

static void type_name_into(StrBuf *sb, const Type *t) {
    switch (t->kind) {
    case TY_ERROR: sb_puts(sb, "<error>"); break;
    case TY_VOID: sb_puts(sb, "void"); break;
    case TY_INT: sb_puts(sb, "int"); break;
    case TY_NUM: sb_puts(sb, "num"); break;
    case TY_BOOL: sb_puts(sb, "bool"); break;
    case TY_STR: sb_puts(sb, "str"); break;
    case TY_STRUCT: sb_puts(sb, t->sd->name); break;
    case TY_ARRAY:
        sb_putc(sb, '[');
        type_name_into(sb, t->elem);
        sb_putc(sb, ']');
        break;
    }
}

const char *type_name(const Type *t) {
    /* small ring of buffers so a diagnostic can mention several types */
    static char *ring[8];
    static int slot;
    StrBuf sb = {0};
    type_name_into(&sb, t);
    slot = (slot + 1) % 8;
    free(ring[slot]);
    ring[slot] = sb_take(&sb);
    return ring[slot];
}

bool type_is_numeric(const Type *t) { return t->kind == TY_INT || t->kind == TY_NUM; }

bool type_is_scalar(const Type *t) {
    return t->kind == TY_INT || t->kind == TY_NUM || t->kind == TY_BOOL || t->kind == TY_STR;
}

/* ============================ constructors ============================ */

Expr *expr_new(ExprKind k, Pos p) {
    Expr *e = xcalloc(1, sizeof *e);
    e->kind = k;
    e->pos = p;
    e->type = ty_error;
    return e;
}

Stmt *stmt_new(StmtKind k, Pos p) {
    Stmt *s = xcalloc(1, sizeof *s);
    s->kind = k;
    s->pos = p;
    return s;
}

/* ============================ AST dump ============================ */

static void indent(FILE *out, int depth) {
    for (int i = 0; i < depth; i++) fputs("  ", out);
}

static void dump_typeref(FILE *out, const TypeRef *t) {
    if (!t) {
        fputs("void", out);
    } else if (t->name) {
        fputs(t->name, out);
    } else {
        fputc('[', out);
        dump_typeref(out, t->elem);
        fputc(']', out);
    }
}

static void dump_expr(FILE *out, const Expr *e, int d);

static void dump_list(FILE *out, const ExprList *l, int d) {
    for (size_t i = 0; i < l->len; i++) dump_expr(out, l->items[i], d);
}

static void dump_expr(FILE *out, const Expr *e, int d) {
    indent(out, d);
    switch (e->kind) {
    case E_INT: fprintf(out, "Int %lld", (long long)e->as.ival); break;
    case E_NUM: { /* shortest representation that round-trips */
        char buf[32];
        snprintf(buf, sizeof buf, "%.15g", e->as.fval);
        if (strtod(buf, NULL) != e->as.fval) snprintf(buf, sizeof buf, "%.17g", e->as.fval);
        fprintf(out, "Num %s", buf);
        break;
    }
    case E_STR: fprintf(out, "Str \"%s\"", e->as.sval); break;
    case E_BOOL: fprintf(out, "Bool %s", e->as.bval ? "true" : "false"); break;
    case E_IDENT: fprintf(out, "Ident %s", e->as.ident.name); break;
    case E_UNARY: fprintf(out, "Unary %s", token_kind_name(e->as.unary.op)); break;
    case E_BINARY: fprintf(out, "Binary %s", token_kind_name(e->as.binary.op)); break;
    case E_CALL: fprintf(out, "Call %s%s", e->as.call.name, e->as.call.builtin ? " (builtin)" : ""); break;
    case E_INDEX: fputs("Index", out); break;
    case E_FIELD: fprintf(out, "Field .%s", e->as.field.name); break;
    case E_ARRAY: fprintf(out, "ArrayLit (%zu elems)", e->as.array.elems.len); break;
    case E_STRUCT_LIT: fprintf(out, "StructLit %s", e->as.slit.name); break;
    }
    fprintf(out, "  : %s\n", type_name(e->type));
    switch (e->kind) {
    case E_UNARY: dump_expr(out, e->as.unary.operand, d + 1); break;
    case E_BINARY:
        dump_expr(out, e->as.binary.lhs, d + 1);
        dump_expr(out, e->as.binary.rhs, d + 1);
        break;
    case E_CALL: dump_list(out, &e->as.call.args, d + 1); break;
    case E_INDEX:
        dump_expr(out, e->as.index.base, d + 1);
        dump_expr(out, e->as.index.index, d + 1);
        break;
    case E_FIELD: dump_expr(out, e->as.field.base, d + 1); break;
    case E_ARRAY: dump_list(out, &e->as.array.elems, d + 1); break;
    case E_STRUCT_LIT:
        for (size_t i = 0; i < e->as.slit.inits.len; i++) {
            indent(out, d + 1);
            fprintf(out, ".%s =\n", e->as.slit.inits.items[i].name);
            dump_expr(out, e->as.slit.inits.items[i].value, d + 2);
        }
        break;
    default: break;
    }
}

static void dump_stmt(FILE *out, const Stmt *s, int d) {
    indent(out, d);
    switch (s->kind) {
    case S_LET:
        fprintf(out, "%s %s : %s\n", s->as.let.is_var ? "Var" : "Let", s->as.let.name,
                s->as.let.sym ? type_name(s->as.let.sym->type) : "?");
        dump_expr(out, s->as.let.init, d + 1);
        break;
    case S_ASSIGN:
        fprintf(out, "Assign %s\n", token_kind_name(s->as.assign.op));
        dump_expr(out, s->as.assign.target, d + 1);
        dump_expr(out, s->as.assign.value, d + 1);
        break;
    case S_EXPR:
        fputs("ExprStmt\n", out);
        dump_expr(out, s->as.expr, d + 1);
        break;
    case S_IF:
        fputs("If\n", out);
        dump_expr(out, s->as.if_.cond, d + 1);
        dump_stmt(out, s->as.if_.then_, d + 1);
        if (s->as.if_.else_) {
            indent(out, d);
            fputs("Else\n", out);
            dump_stmt(out, s->as.if_.else_, d + 1);
        }
        break;
    case S_WHILE:
        fputs("While\n", out);
        dump_expr(out, s->as.while_.cond, d + 1);
        dump_stmt(out, s->as.while_.body, d + 1);
        break;
    case S_FOR:
        fprintf(out, "For %s in\n", s->as.for_.var);
        dump_expr(out, s->as.for_.start, d + 1);
        dump_expr(out, s->as.for_.end, d + 1);
        dump_stmt(out, s->as.for_.body, d + 1);
        break;
    case S_BREAK: fputs("Break\n", out); break;
    case S_CONTINUE: fputs("Continue\n", out); break;
    case S_RETURN:
        fputs("Return\n", out);
        if (s->as.ret.value) dump_expr(out, s->as.ret.value, d + 1);
        break;
    case S_BLOCK:
        fputs("Block\n", out);
        for (size_t i = 0; i < s->as.block.stmts.len; i++) dump_stmt(out, s->as.block.stmts.items[i], d + 1);
        break;
    }
}

void ast_dump(FILE *out, const Program *prog) {
    for (size_t i = 0; i < prog->decls.len; i++) {
        const Decl *dc = &prog->decls.items[i];
        switch (dc->kind) {
        case D_STRUCT: {
            const StructDecl *sd = dc->as.sd;
            fprintf(out, "Struct %s\n", sd->name);
            for (size_t f = 0; f < sd->fields.len; f++) {
                fprintf(out, "  Field %s : ", sd->fields.items[f].name);
                dump_typeref(out, sd->fields.items[f].tref);
                fputc('\n', out);
            }
            break;
        }
        case D_CONST:
            fprintf(out, "Const %s : %s\n", dc->as.cd->name,
                    dc->as.cd->sym ? type_name(dc->as.cd->sym->type) : "?");
            dump_expr(out, dc->as.cd->init, 1);
            break;
        case D_FN: {
            const FnDecl *fn = dc->as.fn;
            fprintf(out, "Fn %s(", fn->name);
            for (size_t p = 0; p < fn->params.len; p++) {
                fprintf(out, "%s%s: ", p ? ", " : "", fn->params.items[p].name);
                dump_typeref(out, fn->params.items[p].tref);
            }
            fputs(") -> ", out);
            dump_typeref(out, fn->ret_ref);
            fputc('\n', out);
            dump_stmt(out, fn->body, 1);
            break;
        }
        }
    }
}

/*
 * C back end.
 *
 * Type mapping:   int -> int64_t     num -> double     bool -> bool
 *                 str -> kd_str      [T] -> kd_aN*     (heap, reference semantics)
 *                 struct S -> kd_s_S (by value)
 *
 * Layout of the generated translation unit:
 *   runtime | forward typedefs | array structs | structs (topological)
 *   | array helpers | constants | prototypes | constant initialiser | functions | main
 */
#include "codegen.h"

#include <math.h>

extern const char kodi_runtime_src[]; /* generated from runtime/kodi_rt.h at build time */

typedef struct {
    StrBuf out;
    int depth;
    int tmp;
} CG;

static void line_start(CG *g) {
    for (int i = 0; i < g->depth; i++) sb_puts(&g->out, "    ");
}

static const char *ctype(const Type *t) {
    static char *ring[8];
    static int slot;
    StrBuf sb = {0};
    switch (t->kind) {
    case TY_VOID: return "void";
    case TY_INT: return "int64_t";
    case TY_NUM: return "double";
    case TY_BOOL: return "bool";
    case TY_STR: return "kd_str";
    case TY_ARRAY: sb_printf(&sb, "kd_a%d *", t->id); break;
    case TY_STRUCT: sb_printf(&sb, "kd_s_%s", t->sd->name); break;
    case TY_ERROR: return "<error>";
    }
    slot = (slot + 1) % 8;
    free(ring[slot]);
    ring[slot] = sb_take(&sb);
    return ring[slot];
}

static void emit_c_string(StrBuf *sb, const char *s) {
    sb_putc(sb, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
        case '"': sb_puts(sb, "\\\""); break;
        case '\\': sb_puts(sb, "\\\\"); break;
        case '\n': sb_puts(sb, "\\n"); break;
        case '\t': sb_puts(sb, "\\t"); break;
        case '\r': sb_puts(sb, "\\r"); break;
        case '?': sb_puts(sb, "\\?"); break; /* no trigraph surprises */
        default:
            if (*p < 0x20 || *p == 0x7f) sb_printf(sb, "\\%03o", *p);
            else sb_putc(sb, (char)*p);
        }
    }
    sb_putc(sb, '"');
}

/* ---------------------------- expressions ---------------------------- */

static void gen_expr(CG *g, const Expr *e);

#define OUT (&g->out)

static void gen_as_num(CG *g, const Expr *e) {
    if (e->type == ty_int) {
        sb_puts(OUT, "(double)(");
        gen_expr(g, e);
        sb_putc(OUT, ')');
    } else {
        gen_expr(g, e);
    }
}

static void gen_num_literal(CG *g, double v) {
    if (isnan(v)) sb_puts(OUT, "NAN");
    else if (isinf(v)) sb_puts(OUT, v > 0 ? "HUGE_VAL" : "(-HUGE_VAL)");
    else {
        char buf[64];
        snprintf(buf, sizeof buf, "%.15g", v); /* shortest form that round-trips exactly */
        if (strtod(buf, NULL) != v) snprintf(buf, sizeof buf, "%.17g", v);
        bool has_point = strpbrk(buf, ".eE") != NULL;
        sb_printf(OUT, v < 0 ? "(%s%s)" : "%s%s", buf, has_point ? "" : ".0");
    }
}

static void gen_binary(CG *g, const Expr *e) {
    const Expr *l = e->as.binary.lhs, *r = e->as.binary.rhs;
    TokenKind op = e->as.binary.op;
    int line = e->pos.line;

    if (op == T_AND || op == T_OR) {
        sb_putc(OUT, '(');
        gen_expr(g, l);
        sb_puts(OUT, op == T_AND ? " && " : " || ");
        gen_expr(g, r);
        sb_putc(OUT, ')');
        return;
    }
    if (l->type == ty_str) { /* concat or comparison */
        if (op == T_PLUS) {
            sb_puts(OUT, "kd_concat(");
            gen_expr(g, l);
            sb_puts(OUT, ", ");
            gen_expr(g, r);
            sb_putc(OUT, ')');
        } else {
            sb_puts(OUT, "(strcmp(");
            gen_expr(g, l);
            sb_puts(OUT, ", ");
            gen_expr(g, r);
            sb_printf(OUT, ") %s 0)", op == T_LT ? "<" : op == T_LE ? "<=" : op == T_GT ? ">" :
                                           op == T_GE ? ">=" : op == T_EQ ? "==" : "!=");
        }
        return;
    }
    if (e->type == ty_int) { /* checked 64-bit integer arithmetic */
        const char *fn = op == T_PLUS ? "kd_iadd" : op == T_MINUS ? "kd_isub" : op == T_STAR ? "kd_imul"
                       : op == T_SLASH ? "kd_idiv" : "kd_imod";
        sb_printf(OUT, "%s(", fn);
        gen_expr(g, l);
        sb_puts(OUT, ", ");
        gen_expr(g, r);
        sb_printf(OUT, ", %d)", line);
        return;
    }
    const char *cop;
    switch (op) {
    case T_PLUS: cop = "+"; break;
    case T_MINUS: cop = "-"; break;
    case T_STAR: cop = "*"; break;
    case T_SLASH: cop = "/"; break;
    case T_LT: cop = "<"; break;
    case T_LE: cop = "<="; break;
    case T_GT: cop = ">"; break;
    case T_GE: cop = ">="; break;
    case T_EQ: cop = "=="; break;
    case T_NE: cop = "!="; break;
    default: cop = "?"; break;
    }
    bool mixed = type_is_numeric(l->type) && l->type != r->type;
    sb_putc(OUT, '(');
    if (mixed || e->type == ty_num) gen_as_num(g, l); else gen_expr(g, l);
    sb_printf(OUT, " %s ", cop);
    if (mixed || e->type == ty_num) gen_as_num(g, r); else gen_expr(g, r);
    sb_putc(OUT, ')');
}

static const char *to_str_fn(const Type *t) {
    return t == ty_int ? "kd_int_str" : t == ty_num ? "kd_num_str" : t == ty_bool ? "kd_bool_str" : "kd_str_str";
}

static const char *print_fn(const Type *t) {
    return t == ty_int ? "kd_print_int" : t == ty_num ? "kd_print_num" : t == ty_bool ? "kd_print_bool"
                                                                        : "kd_print_str";
}

static void gen_args(CG *g, const ExprList *args, bool as_num) {
    for (size_t i = 0; i < args->len; i++) {
        if (i) sb_puts(OUT, ", ");
        if (as_num) gen_as_num(g, args->items[i]); else gen_expr(g, args->items[i]);
    }
}

#define A(i) (e->as.call.args.items[i])

static void gen_builtin(CG *g, const Expr *e) {
    const ExprList *args = &e->as.call.args;
    int line = e->pos.line;
    switch (e->as.call.builtin) {
    case B_PRINT:
    case B_WRITE: {
        sb_putc(OUT, '(');
        for (size_t i = 0; i < args->len; i++) {
            sb_printf(OUT, "%s(", print_fn(A(i)->type));
            gen_expr(g, A(i));
            sb_puts(OUT, "), ");
        }
        sb_puts(OUT, e->as.call.builtin == B_PRINT ? "kd_print_nl())" : "(void)0)");
        return;
    }
    case B_STR:
        sb_printf(OUT, "%s(", to_str_fn(A(0)->type));
        gen_expr(g, A(0));
        sb_putc(OUT, ')');
        return;
    case B_MONEY: sb_puts(OUT, "kd_money("); gen_as_num(g, A(0)); sb_putc(OUT, ')'); return;
    case B_FMT:
        sb_puts(OUT, "kd_fmt(");
        gen_as_num(g, A(0));
        sb_puts(OUT, ", ");
        gen_expr(g, A(1));
        sb_putc(OUT, ')');
        return;
    case B_LPAD:
    case B_RPAD:
        sb_puts(OUT, "kd_pad(");
        gen_args(g, args, false);
        sb_printf(OUT, ", %s)", e->as.call.builtin == B_LPAD ? "true" : "false");
        return;
    case B_MIN:
    case B_MAX: {
        bool ints = e->type == ty_int;
        sb_printf(OUT, "kd_%c%s(", ints ? 'i' : 'n', e->as.call.builtin == B_MIN ? "min" : "max");
        gen_args(g, args, !ints);
        sb_putc(OUT, ')');
        return;
    }
    case B_ABS:
        if (e->type == ty_int) {
            sb_puts(OUT, "kd_iabs(");
            gen_expr(g, A(0));
            sb_printf(OUT, ", %d)", line);
        } else {
            sb_puts(OUT, "fabs(");
            gen_expr(g, A(0));
            sb_putc(OUT, ')');
        }
        return;
    case B_FLOOR: sb_puts(OUT, "floor("); gen_as_num(g, A(0)); sb_putc(OUT, ')'); return;
    case B_CEIL: sb_puts(OUT, "ceil("); gen_as_num(g, A(0)); sb_putc(OUT, ')'); return;
    case B_SQRT: sb_puts(OUT, "sqrt("); gen_as_num(g, A(0)); sb_putc(OUT, ')'); return;
    case B_POW: sb_puts(OUT, "pow("); gen_args(g, args, true); sb_putc(OUT, ')'); return;
    case B_ROUND:
        sb_puts(OUT, "kd_round(");
        gen_as_num(g, A(0));
        sb_puts(OUT, ", ");
        if (args->len == 2) gen_expr(g, A(1)); else sb_puts(OUT, "0");
        sb_putc(OUT, ')');
        return;
    case B_TO_INT:
        if (A(0)->type == ty_int) {
            gen_expr(g, A(0));
        } else {
            sb_puts(OUT, "kd_to_int(");
            gen_expr(g, A(0));
            sb_printf(OUT, ", %d)", line);
        }
        return;
    case B_TO_NUM: gen_as_num(g, A(0)); return;
    case B_LEN:
        if (A(0)->type == ty_str) {
            sb_puts(OUT, "(int64_t)strlen(");
            gen_expr(g, A(0));
            sb_putc(OUT, ')');
        } else {
            sb_putc(OUT, '(');
            gen_expr(g, A(0));
            sb_puts(OUT, ")->len");
        }
        return;
    case B_PUSH:
        sb_printf(OUT, "kd_a%d_push(", A(0)->type->id);
        gen_expr(g, A(0));
        sb_puts(OUT, ", ");
        gen_expr(g, A(1));
        sb_putc(OUT, ')');
        return;
    case B_ARG_COUNT: sb_puts(OUT, "(int64_t)(kd_argc - 1)"); return;
    case B_ARG_NUM:
        sb_puts(OUT, "kd_arg_num(");
        gen_args(g, args, false);
        sb_printf(OUT, ", %d)", line);
        return;
    case B_ARG_STR: sb_puts(OUT, "kd_arg_str("); gen_args(g, args, false); sb_putc(OUT, ')'); return;
    case B_ASSERT:
        sb_puts(OUT, "kd_assert(");
        gen_args(g, args, false);
        sb_printf(OUT, ", %d)", line);
        return;
    case B_EXIT: sb_puts(OUT, "kd_exit("); gen_expr(g, A(0)); sb_putc(OUT, ')'); return;
    case B_NONE: break;
    }
}
#undef A

static void gen_expr(CG *g, const Expr *e) {
    switch (e->kind) {
    case E_INT:
        if (e->as.ival == INT64_MIN) sb_puts(OUT, "INT64_MIN");
        else sb_printf(OUT, e->as.ival < 0 ? "(INT64_C(%lld))" : "INT64_C(%lld)", (long long)e->as.ival);
        break;
    case E_NUM: gen_num_literal(g, e->as.fval); break;
    case E_STR:
        sb_puts(OUT, "((kd_str)");
        emit_c_string(OUT, e->as.sval);
        sb_putc(OUT, ')');
        break;
    case E_BOOL: sb_puts(OUT, e->as.bval ? "true" : "false"); break;
    case E_IDENT: sb_puts(OUT, e->as.ident.sym->cname); break;
    case E_UNARY:
        if (e->as.unary.op == T_NOT) {
            sb_puts(OUT, "(!");
            gen_expr(g, e->as.unary.operand);
            sb_putc(OUT, ')');
        } else if (e->type == ty_int) {
            sb_puts(OUT, "kd_ineg(");
            gen_expr(g, e->as.unary.operand);
            sb_printf(OUT, ", %d)", e->pos.line);
        } else {
            sb_puts(OUT, "(-");
            gen_expr(g, e->as.unary.operand);
            sb_putc(OUT, ')');
        }
        break;
    case E_BINARY: gen_binary(g, e); break;
    case E_CALL:
        if (e->as.call.builtin) {
            gen_builtin(g, e);
        } else {
            sb_printf(OUT, "kf_%s(", e->as.call.name);
            gen_args(g, &e->as.call.args, false);
            sb_putc(OUT, ')');
        }
        break;
    case E_INDEX:
        sb_printf(OUT, "(*kd_a%d_at(", e->as.index.base->type->id);
        gen_expr(g, e->as.index.base);
        sb_puts(OUT, ", ");
        gen_expr(g, e->as.index.index);
        sb_printf(OUT, ", %d))", e->pos.line);
        break;
    case E_FIELD:
        sb_putc(OUT, '(');
        gen_expr(g, e->as.field.base);
        sb_printf(OUT, ").f_%s", e->as.field.name);
        break;
    case E_ARRAY: {
        const ExprList *el = &e->as.array.elems;
        if (el->len == 0) {
            sb_printf(OUT, "kd_a%d_new(0, NULL)", e->type->id);
            break;
        }
        sb_printf(OUT, "kd_a%d_new(%zu, (%s[]){", e->type->id, el->len, ctype(e->type->elem));
        bool widen = e->type->elem == ty_num;
        gen_args(g, el, widen);
        sb_puts(OUT, "})");
        break;
    }
    case E_STRUCT_LIT: {
        const StructDecl *sd = e->as.slit.sd;
        sb_printf(OUT, "((kd_s_%s){", sd->name);
        for (size_t f = 0; f < sd->fields.len; f++) {
            sb_printf(OUT, "%s.f_%s = ", f ? ", " : "", sd->fields.items[f].name);
            if (sd->fields.items[f].type == ty_num) gen_as_num(g, e->as.slit.ordered[f]);
            else gen_expr(g, e->as.slit.ordered[f]);
        }
        sb_puts(OUT, "})");
        break;
    }
    }
}

static bool contains_index(const Expr *e) {
    switch (e->kind) {
    case E_INDEX: return true;
    case E_FIELD: return contains_index(e->as.field.base);
    default: return false;
    }
}

/* Conditions are emitted without one redundant outer pair of parentheses:
 * clang's -Wparentheses-equality flags `if ((a == b))`. */
static void gen_cond(CG *g, const Expr *e) {
    StrBuf saved = g->out;
    g->out = (StrBuf){0};
    gen_expr(g, e);
    char *c = sb_take(&g->out);
    g->out = saved;
    size_t n = strlen(c);
    bool strip = n >= 2 && c[0] == '(' && c[n - 1] == ')';
    if (strip) { /* only if the first '(' closes at the very end */
        int depth = 0;
        bool in_str = false;
        for (size_t i = 0; i < n - 1; i++) {
            if (in_str) {
                if (c[i] == '\\') i++;
                else if (c[i] == '"') in_str = false;
            } else if (c[i] == '"') in_str = true;
            else if (c[i] == '(') depth++;
            else if (c[i] == ')' && --depth == 0) {
                strip = false;
                break;
            }
        }
    }
    if (strip) sb_putn(OUT, c + 1, n - 2);
    else sb_puts(OUT, c);
    free(c);
}

/* ---------------------------- statements ---------------------------- */

static void gen_stmt(CG *g, const Stmt *s);

static void gen_block_body(CG *g, const Stmt *b) {
    sb_puts(OUT, "{\n");
    g->depth++;
    for (size_t i = 0; i < b->as.block.stmts.len; i++) gen_stmt(g, b->as.block.stmts.items[i]);
    g->depth--;
    line_start(g);
    sb_putc(OUT, '}');
}

static void gen_assign(CG *g, const Stmt *s) {
    const Expr *t = s->as.assign.target, *v = s->as.assign.value;
    TokenKind op = s->as.assign.op;
    const char *tt = ctype(t->type);
    int line = s->pos.line;

    /* Evaluate the right-hand side first, into a temporary, whenever the
     * target goes through an array element: the RHS may push() to the same
     * array and move its storage. */
    bool via_tmp = op != T_ASSIGN || contains_index(t);
    if (!via_tmp) {
        gen_expr(g, t);
        sb_puts(OUT, " = ");
        if (t->type == ty_num) gen_as_num(g, v); else gen_expr(g, v);
        sb_puts(OUT, ";\n");
        return;
    }
    int id = g->tmp++;
    sb_printf(OUT, "{ %s kd_t%d = ", ctype(v->type), id);
    gen_expr(g, v);
    sb_printf(OUT, "; %s *kd_p%d = &", tt, id);
    gen_expr(g, t);
    sb_printf(OUT, "; *kd_p%d = ", id);
    if (op == T_ASSIGN) {
        sb_printf(OUT, "kd_t%d", id);
    } else if (t->type == ty_str) {
        sb_printf(OUT, "kd_concat(*kd_p%d, kd_t%d)", id, id);
    } else if (t->type == ty_int) {
        const char *fn = op == T_PLUS_ASSIGN ? "kd_iadd" : op == T_MINUS_ASSIGN ? "kd_isub"
                       : op == T_STAR_ASSIGN ? "kd_imul" : "kd_idiv";
        sb_printf(OUT, "%s(*kd_p%d, kd_t%d, %d)", fn, id, id, line);
    } else {
        char c = op == T_PLUS_ASSIGN ? '+' : op == T_MINUS_ASSIGN ? '-' : op == T_STAR_ASSIGN ? '*' : '/';
        sb_printf(OUT, "*kd_p%d %c (double)kd_t%d", id, c, id);
    }
    sb_puts(OUT, "; }\n");
}

static void gen_stmt(CG *g, const Stmt *s) {
    line_start(g);
    switch (s->kind) {
    case S_LET: {
        const Symbol *sym = s->as.let.sym;
        sb_printf(OUT, "%s %s%s = ", ctype(sym->type), sym->cname, sym->used ? "" : " KD_UNUSED");
        if (sym->type == ty_num) gen_as_num(g, s->as.let.init); else gen_expr(g, s->as.let.init);
        sb_puts(OUT, ";\n");
        break;
    }
    case S_ASSIGN: gen_assign(g, s); break;
    case S_EXPR:
        sb_puts(OUT, "(void)");
        gen_expr(g, s->as.expr);
        sb_puts(OUT, ";\n");
        break;
    case S_IF: {
        const Stmt *cur = s;
        sb_puts(OUT, "if (");
        for (;;) {
            gen_cond(g, cur->as.if_.cond);
            sb_puts(OUT, ") ");
            gen_block_body(g, cur->as.if_.then_);
            const Stmt *el = cur->as.if_.else_;
            if (!el) break;
            if (el->kind == S_IF) {
                sb_puts(OUT, " else if (");
                cur = el;
                continue;
            }
            sb_puts(OUT, " else ");
            gen_block_body(g, el);
            break;
        }
        sb_putc(OUT, '\n');
        break;
    }
    case S_WHILE:
        sb_puts(OUT, "while (");
        gen_cond(g, s->as.while_.cond);
        sb_puts(OUT, ") ");
        gen_block_body(g, s->as.while_.body);
        sb_putc(OUT, '\n');
        break;
    case S_FOR: {
        const char *v = s->as.for_.sym->cname;
        int id = g->tmp++;
        sb_printf(OUT, "for (int64_t %s%s = ", v, s->as.for_.sym->used ? "" : " KD_UNUSED");
        gen_expr(g, s->as.for_.start);
        sb_printf(OUT, ", kd_end%d = ", id);
        gen_expr(g, s->as.for_.end);
        sb_printf(OUT, "; %s < kd_end%d; %s++) ", v, id, v);
        gen_block_body(g, s->as.for_.body);
        sb_putc(OUT, '\n');
        break;
    }
    case S_BREAK: sb_puts(OUT, "break;\n"); break;
    case S_CONTINUE: sb_puts(OUT, "continue;\n"); break;
    case S_RETURN:
        if (s->as.ret.value) {
            sb_puts(OUT, "return ");
            gen_expr(g, s->as.ret.value);
            sb_puts(OUT, ";\n");
        } else {
            sb_puts(OUT, "return;\n");
        }
        break;
    case S_BLOCK:
        gen_block_body(g, s);
        sb_putc(OUT, '\n');
        break;
    }
}

/* ---------------------------- declarations ---------------------------- */

static void emit_struct(CG *g, StructDecl *sd) {
    if (sd->visit == 2) return;
    sd->visit = 2;
    for (size_t f = 0; f < sd->fields.len; f++) /* by-value dependencies first */
        if (sd->fields.items[f].type->kind == TY_STRUCT) emit_struct(g, sd->fields.items[f].type->sd);
    sb_printf(OUT, "struct kd_s_%s {\n", sd->name);
    for (size_t f = 0; f < sd->fields.len; f++)
        sb_printf(OUT, "    %s f_%s;\n", ctype(sd->fields.items[f].type), sd->fields.items[f].name);
    if (sd->fields.len == 0) sb_puts(OUT, "    char kd_empty;\n");
    sb_puts(OUT, "};\n\n");
}

static void emit_fn_sig(CG *g, const FnDecl *fn) {
    sb_printf(OUT, "static %s kf_%s(", ctype(fn->ret), fn->name);
    if (fn->params.len == 0) sb_puts(OUT, "void");
    for (size_t p = 0; p < fn->params.len; p++)
        sb_printf(OUT, "%s%s %s%s", p ? ", " : "", ctype(fn->params.items[p].sym->type),
                  fn->params.items[p].sym->cname, fn->params.items[p].sym->used ? "" : " KD_UNUSED");
    sb_putc(OUT, ')');
}

char *codegen_c(const Module *m, const char *source_path) {
    CG g0 = {0}, *g = &g0;

    sb_puts(OUT, "/* Generated by kodic " KODI_VERSION " from ");
    sb_puts(OUT, source_path);
    sb_puts(OUT, " - do not edit. */\n#define KD_SOURCE ");
    emit_c_string(OUT, source_path);
    sb_puts(OUT, "\n");
    sb_puts(OUT, kodi_runtime_src);
    sb_puts(OUT, "\n/* ====================== program ====================== */\n\n");

    const TypeList *types = types_all();
    for (size_t i = 0; i < types->len; i++) {
        const Type *t = types->items[i];
        if (t->kind == TY_ARRAY) sb_printf(OUT, "typedef struct kd_a%d kd_a%d;\n", t->id, t->id);
        else sb_printf(OUT, "typedef struct kd_s_%s kd_s_%s;\n", t->sd->name, t->sd->name);
    }
    if (types->len) sb_putc(OUT, '\n');
    for (size_t i = 0; i < types->len; i++) {
        const Type *t = types->items[i];
        if (t->kind == TY_ARRAY)
            sb_printf(OUT, "struct kd_a%d { %s *data; int64_t len, cap; }; /* %s */\n", t->id, ctype(t->elem),
                      type_name(t));
    }
    sb_putc(OUT, '\n');
    for (size_t i = 0; i < m->structs.len; i++) m->structs.items[i]->visit = 0;
    for (size_t i = 0; i < m->structs.len; i++) emit_struct(g, m->structs.items[i]);

    for (size_t i = 0; i < types->len; i++) {
        const Type *t = types->items[i];
        if (t->kind != TY_ARRAY) continue;
        int id = t->id;
        const char *et = ctype(t->elem);
        char *elem = xstrdup(et);
        sb_printf(OUT,
                  "static kd_a%d *kd_a%d_new(int64_t n, const %s *init) {\n"
                  "    kd_a%d *a = kd_alloc(sizeof *a);\n"
                  "    a->len = n;\n"
                  "    a->cap = n > 4 ? n : 4;\n"
                  "    a->data = kd_alloc(sizeof(%s) * (size_t)a->cap);\n"
                  "    if (n) memcpy(a->data, init, sizeof(%s) * (size_t)n);\n"
                  "    return a;\n}\n",
                  id, id, elem, id, elem, elem);
        sb_printf(OUT,
                  "static inline %s *kd_a%d_at(kd_a%d *a, int64_t i, int line) {\n"
                  "    if (i < 0 || i >= a->len)\n"
                  "        kd_panic(line, \"index %%\" PRId64 \" is out of bounds for array of length %%\" PRId64, "
                  "i, a->len);\n"
                  "    return &a->data[i];\n}\n",
                  elem, id, id);
        sb_printf(OUT,
                  "static void kd_a%d_push(kd_a%d *a, %s v) {\n"
                  "    if (a->len == a->cap) {\n"
                  "        a->cap *= 2;\n"
                  "        a->data = kd_realloc(a->data, sizeof(%s) * (size_t)a->cap);\n"
                  "    }\n"
                  "    a->data[a->len++] = v;\n}\n\n",
                  id, id, elem, elem);
        free(elem);
    }

    for (size_t i = 0; i < m->consts.len; i++) {
        const Symbol *sym = m->consts.items[i]->sym;
        sb_printf(OUT, "static %s %s;\n", ctype(sym->type), sym->cname);
    }
    if (m->consts.len) sb_putc(OUT, '\n');

    for (size_t i = 0; i < m->fns.len; i++) {
        emit_fn_sig(g, m->fns.items[i]);
        sb_puts(OUT, ";\n");
    }
    sb_puts(OUT, "\nstatic void kd_init_consts(void) {\n");
    g->depth = 1;
    for (size_t i = 0; i < m->consts.len; i++) {
        const ConstDecl *cd = m->consts.items[i];
        line_start(g);
        sb_printf(OUT, "%s = ", cd->sym->cname);
        if (cd->sym->type == ty_num) gen_as_num(g, cd->init); else gen_expr(g, cd->init);
        sb_puts(OUT, ";\n");
    }
    g->depth = 0;
    sb_puts(OUT, "}\n\n");

    for (size_t i = 0; i < m->fns.len; i++) {
        const FnDecl *fn = m->fns.items[i];
        sb_printf(OUT, "/* %s:%d */\n", source_path, fn->pos.line);
        emit_fn_sig(g, fn);
        sb_putc(OUT, ' ');
        g->depth = 0;
        gen_block_body(g, fn->body);
        sb_puts(OUT, "\n\n");
    }

    sb_puts(OUT, "int main(int argc, char **argv) {\n"
                 "    kd_argc = argc;\n"
                 "    kd_argv = argv;\n"
                 "    kd_init_consts();\n");
    if (m->main_fn->ret == ty_int)
        sb_puts(OUT, "    int status = (int)kf_main();\n    fflush(stdout);\n    return status;\n}\n");
    else
        sb_puts(OUT, "    kf_main();\n    return 0;\n}\n");
    return sb_take(&g->out);
}

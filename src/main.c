/*
 * kodic - the Kodi compiler driver.
 *
 *   source.kodi --lex--> tokens --parse--> AST --sema--> typed AST
 *               --codegen--> C11 --cc--> native executable
 */
#define _GNU_SOURCE
#include <errno.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "codegen.h"
#include "parser.h"

extern char **environ;

typedef enum { MODE_BUILD, MODE_TOKENS, MODE_AST, MODE_EMIT_C, MODE_RUN, MODE_CHECK } Mode;

typedef struct {
    Mode mode;
    const char *input;
    const char *output;
    bool verbose;
    bool keep_c;
    bool optimize;
    int run_argc;
    char **run_argv;
} Options;

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

static bool g_verbose;
static double g_phase_start;

static void phase_begin(const char *name) {
    if (!g_verbose) return;
    fprintf(stderr, "[kodic] %-9s ", name);
    g_phase_start = now_ms();
}

static void phase_end(const char *fmt, ...) KD_PRINTF(1, 2);
static void phase_end(const char *fmt, ...) {
    if (!g_verbose) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "  (%.2f ms)\n", now_ms() - g_phase_start);
}

static void usage(FILE *out) {
    fputs("kodic " KODI_VERSION " - compiler for the Kodi programming language\n"
          "\n"
          "usage: kodic [options] <file.kodi> [-- program args...]\n"
          "\n"
          "  -o <file>     write the executable (or C with --emit-c) to <file>\n"
          "  --run         compile, then run the program with the args after '--'\n"
          "  --check       type-check only; report diagnostics\n"
          "  --tokens      print the token stream and stop\n"
          "  --ast         print the type-annotated syntax tree and stop\n"
          "  --emit-c      print the generated C code and stop\n"
          "  --keep-c      keep the intermediate .c file next to the executable\n"
          "  -O0           compile the generated C without optimisation\n"
          "  -v            verbose: show every compiler phase with timings\n"
          "  --version     print version\n"
          "\n"
          "environment: KODI_CC selects the C compiler (default: cc), NO_COLOR disables colour\n",
          out);
}

static Options parse_options(int argc, char **argv) {
    Options o = {.mode = MODE_BUILD, .optimize = true};
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--")) {
            o.run_argc = argc - i - 1;
            o.run_argv = argv + i + 1;
            break;
        } else if (!strcmp(a, "-o")) {
            if (++i >= argc) fatal("-o requires a file name");
            o.output = argv[i];
        } else if (!strcmp(a, "--run")) o.mode = MODE_RUN;
        else if (!strcmp(a, "--check")) o.mode = MODE_CHECK;
        else if (!strcmp(a, "--tokens")) o.mode = MODE_TOKENS;
        else if (!strcmp(a, "--ast")) o.mode = MODE_AST;
        else if (!strcmp(a, "--emit-c")) o.mode = MODE_EMIT_C;
        else if (!strcmp(a, "--keep-c")) o.keep_c = true;
        else if (!strcmp(a, "-O0")) o.optimize = false;
        else if (!strcmp(a, "-v") || !strcmp(a, "--verbose")) o.verbose = true;
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) usage(stdout), exit(0);
        else if (!strcmp(a, "--version")) puts("kodic " KODI_VERSION), exit(0);
        else if (a[0] == '-' && a[1]) fprintf(stderr, "kodic: unknown option '%s'\n\n", a), usage(stderr), exit(2);
        else if (o.input) fatal("multiple input files given ('%s' and '%s')", o.input, a);
        else o.input = a;
    }
    if (!o.input) usage(stderr), exit(2);
    return o;
}

static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) fatal("cannot open '%s': %s", path, strerror(errno));
    StrBuf sb = {0};
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) sb_putn(&sb, buf, n);
    if (ferror(f)) fatal("error reading '%s'", path);
    fclose(f);
    *len = sb.len;
    char *text = sb_take(&sb);
    if (memchr(text, '\0', *len)) fatal("'%s' contains NUL bytes; is it a text file?", path);
    return text;
}

static void write_file(const char *path, const char *data) {
    FILE *f = fopen(path, "wb");
    if (!f) fatal("cannot write '%s': %s", path, strerror(errno));
    size_t len = strlen(data);
    if (fwrite(data, 1, len, f) != len || fclose(f) != 0) fatal("error writing '%s'", path);
}

static char *default_output(const char *input) {
    const char *base = strrchr(input, '/');
    base = base ? base + 1 : input;
    const char *dot = strrchr(base, '.');
    size_t n = dot && dot != base ? (size_t)(dot - base) : strlen(base);
    StrBuf sb = {0};
    sb_putn(&sb, input, (size_t)(base - input));
    sb_putn(&sb, base, n);
    if (!strcmp(sb.buf, input)) sb_puts(&sb, ".out");
    return sb_take(&sb);
}

/* posix_spawn rather than system(): no shell, so paths are never re-parsed. */
static int run_process(char *const argv[]) {
    pid_t pid;
    int rc = posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ);
    if (rc != 0) fatal("cannot start '%s': %s", argv[0], strerror(rc));
    int status;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) fatal("waitpid failed: %s", strerror(errno));
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 1;
}

static void dump_tokens(const TokenList *toks) {
    printf("%-9s %-16s %s\n", "LINE:COL", "KIND", "LEXEME");
    for (size_t i = 0; i < toks->len; i++) {
        const Token *t = &toks->items[i];
        char loc[32];
        snprintf(loc, sizeof loc, "%d:%d", t->pos.line, t->pos.col);
        printf("%-9s %-16s ", loc, token_kind_id(t->kind));
        switch (t->kind) {
        case T_EOF: break;
        case T_INT: printf("%.*s  (= %lld)", t->len, t->start, (long long)t->as.ival); break;
        case T_NUM: printf("%.*s  (= %.17g)", t->len, t->start, t->as.fval); break;
        default: printf("%.*s", t->len, t->start);
        }
        putchar('\n');
    }
}

int main(int argc, char **argv) {
    Options o = parse_options(argc, argv);
    g_verbose = o.verbose;
    double t0 = now_ms();

    Source src = {.path = o.input};
    phase_begin("read");
    src.text = read_file(o.input, &src.len);
    phase_end("%s (%zu bytes)", o.input, src.len);
    diag_init(&src, isatty(STDERR_FILENO) && !getenv("NO_COLOR"));
    types_init();

    phase_begin("lex");
    TokenList toks = lex(&src);
    phase_end("%zu tokens", toks.len);
    if (o.mode == MODE_TOKENS) {
        dump_tokens(&toks);
        return diag_error_count() ? 1 : 0;
    }

    phase_begin("parse");
    Program prog = parse(&toks);
    phase_end("%zu top-level declarations", prog.decls.len);
    if (diag_error_count()) goto failed;

    phase_begin("sema");
    Module mod = sema_check(&prog);
    phase_end("%zu structs, %zu constants, %zu functions type-checked", mod.structs.len, mod.consts.len,
              mod.fns.len);
    if (diag_error_count()) goto failed;

    if (o.mode == MODE_AST) {
        ast_dump(stdout, &prog);
        return 0;
    }
    if (o.mode == MODE_CHECK) {
        fprintf(stderr, "%s: ok (%d warning%s)\n", o.input, diag_warning_count(),
                diag_warning_count() == 1 ? "" : "s");
        return 0;
    }

    phase_begin("codegen");
    char *csrc = codegen_c(&mod, o.input);
    phase_end("%zu bytes of C", strlen(csrc));

    if (o.mode == MODE_EMIT_C) {
        if (o.output) write_file(o.output, csrc);
        else fputs(csrc, stdout);
        return 0;
    }

    char *exe;
    char tmp_exe[] = "/tmp/kodi-run-XXXXXX";
    if (o.mode == MODE_RUN && !o.output) {
        int fd = mkstemp(tmp_exe);
        if (fd < 0) fatal("cannot create temporary file: %s", strerror(errno));
        close(fd);
        exe = tmp_exe;
    } else {
        exe = o.output ? xstrdup(o.output) : default_output(o.input);
    }

    char *cpath;
    if (o.keep_c) {
        StrBuf sb = {0};
        sb_printf(&sb, "%s.c", exe);
        cpath = sb_take(&sb);
        write_file(cpath, csrc);
    } else {
        cpath = xstrdup("/tmp/kodi-XXXXXX.c");
        int fd = mkstemps(cpath, 2);
        if (fd < 0) fatal("cannot create temporary file: %s", strerror(errno));
        FILE *f = fdopen(fd, "wb");
        if (!f || fputs(csrc, f) < 0 || fclose(f) != 0) fatal("cannot write '%s'", cpath);
    }

    const char *cc = getenv("KODI_CC");
    if (!cc || !*cc) cc = "cc";
    char *cc_argv[] = {(char *)cc, "-std=c11", o.optimize ? "-O2" : "-O0", "-w", "-o", exe, cpath, "-lm", NULL};
    phase_begin("cc");
    if (g_verbose) {
        for (char **a = cc_argv; *a; a++) fprintf(stderr, "%s ", *a);
    }
    int rc = run_process(cc_argv);
    if (!o.keep_c) unlink(cpath);
    if (rc != 0) {
        if (g_verbose) fputc('\n', stderr);
        fatal("C compiler '%s' failed with status %d (this is a kodic bug; rerun with --keep-c)", cc, rc);
    }
    phase_end("-> %s", exe);
    if (g_verbose) fprintf(stderr, "[kodic] total     %.2f ms\n", now_ms() - t0);

    if (o.mode == MODE_RUN) {
        char **pargv = xcalloc((size_t)o.run_argc + 2, sizeof *pargv);
        pargv[0] = exe[0] == '/' ? exe : NULL;
        if (!pargv[0]) {
            StrBuf sb = {0};
            sb_printf(&sb, "./%s", exe);
            pargv[0] = sb_take(&sb);
        }
        for (int i = 0; i < o.run_argc; i++) pargv[i + 1] = o.run_argv[i];
        fflush(stdout);
        int status = run_process(pargv);
        if (exe == tmp_exe) unlink(tmp_exe);
        return status;
    }
    return 0;

failed:
    fprintf(stderr, "%s: compilation failed with %d error%s\n", o.input, diag_error_count(),
            diag_error_count() == 1 ? "" : "s");
    return 1;
}

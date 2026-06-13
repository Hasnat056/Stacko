#include "lexer.h"
#include "parser.h"
#include "symbol.h"
#include "codegen.h"
#include <string.h>
#include <errno.h>

/* ---------------------------------------------------------------- read file */
static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "stackoc: cannot open '%s': %s\n", path, strerror(errno)); exit(1); }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    rewind(f);
    char *buf = malloc(sz + 1);
    if (!buf) { fclose(f); die("out of memory"); }
    fread(buf, 1, sz, f);
    buf[sz] = '\0';
    fclose(f);
    return buf;
}

/* ---------------------------------------------------------------- strip extension */
static char *strip_ext(const char *path, Arena *a) {
    const char *dot = strrchr(path, '.');
    const char *slash = strrchr(path, '/');
    if (dot && (!slash || dot > slash)) {
        size_t n = (size_t)(dot - path);
        char *r = arena_alloc(a, n+1);
        memcpy(r, path, n);
        r[n] = '\0';
        return r;
    }
    return arena_strdup(a, path);
}

/* ---------------------------------------------------------------- run shell command, check exit */
static void run_cmd(const char *cmd) {
    int r = system(cmd);
    if (r != 0) { fprintf(stderr, "stackoc: command failed: %s\n", cmd); exit(1); }
}

/* ---------------------------------------------------------------- main */
int main(int argc, char **argv) {
    const char *input     = NULL;
    const char *outname   = NULL;
    int         emit_asm  = 0;   /* -S: stop after .asm */
    int         keep_asm  = 0;   /* --keep-asm */
    int         dump_toks = 0;
    int         dump_ast_ = 0;

    for (int i = 1; i < argc; i++) {
        if      (strcmp(argv[i], "-h")         == 0 ||
                 strcmp(argv[i], "--help")      == 0) {
            printf("Usage: stackoc <file.stk> [-o output] [-S] [--keep-asm]\n");
            printf("\n");
            printf("Options:\n");
            printf("  -o <file>      Output binary name (default: input basename)\n");
            printf("  -S, --emit-asm Emit assembly only (.asm), do not assemble or link\n");
            printf("  --keep-asm     Keep the .asm file after assembling\n");
            printf("  --dump-tokens  Print token list and exit (debug)\n");
            printf("  --dump-ast     Print AST and exit (debug)\n");
            printf("  -h, --help     Show this help\n");
            printf("\n");
            printf("Requires nasm and ld on PATH for full compilation.\n");
            return 0;
        }
        else if (strcmp(argv[i], "-o")         == 0 && i+1 < argc) outname  = argv[++i];
        else if (strcmp(argv[i], "-S")         == 0) emit_asm  = 1;
        else if (strcmp(argv[i], "--emit-asm") == 0) emit_asm  = 1;
        else if (strcmp(argv[i], "--keep-asm") == 0) keep_asm  = 1;
        else if (strcmp(argv[i], "--dump-tokens")==0) dump_toks = 1;
        else if (strcmp(argv[i], "--dump-ast")  ==0)  dump_ast_ = 1;
        else if (argv[i][0] == '-') {
            fprintf(stderr, "stackoc: unknown flag '%s'\n", argv[i]); exit(1);
        } else {
            if (input) { fprintf(stderr, "stackoc: multiple input files\n"); exit(1); }
            input = argv[i];
        }
    }

    if (!input) {
        fprintf(stderr, "usage: stackoc <file.stk> [-o out] [-S] [--keep-asm] [--dump-tokens] [--dump-ast]\n");
        exit(1);
    }

    Arena *arena = arena_new(1 << 22); /* 4 MB */

    /* derive output basename */
    char *base = outname ? arena_strdup(arena, outname) : strip_ext(input, arena);

    /* asm output path */
    size_t blen = strlen(base);
    char *asm_path = arena_alloc(arena, blen + 5);
    memcpy(asm_path, base, blen);
    memcpy(asm_path + blen, ".asm", 5);

    /* ---- Phase 1: lex ---- */
    char *src = read_file(input);
    TokenList tl = lex(src, input, arena);
    if (dump_toks) { dump_tokens(&tl); return 0; }

    /* ---- Phase 2: parse ---- */
    /* set filename for error messages */
    NodeList nl = parse(&tl, arena);
    if (dump_ast_) { dump_ast(&nl, 0); return 0; }

    /* ---- Phase 3: type check ---- */
    type_check(&nl, arena);

    /* ---- Phase 4: codegen ---- */
    FILE *afp = fopen(asm_path, "w");
    if (!afp) { fprintf(stderr, "stackoc: cannot write '%s'\n", asm_path); exit(1); }
    codegen(&nl, afp, arena);
    fclose(afp);

    if (emit_asm) return 0;

    /* ---- assemble + link ---- */
    char cmd[2048];
    char *obj_path = arena_alloc(arena, blen + 3);
    memcpy(obj_path, base, blen);
    memcpy(obj_path + blen, ".o", 3);

    snprintf(cmd, sizeof(cmd), "nasm -felf64 \"%s\" -o \"%s\"", asm_path, obj_path);
    run_cmd(cmd);

    snprintf(cmd, sizeof(cmd), "ld \"%s\" -o \"%s\"", obj_path, base);
    run_cmd(cmd);

    /* clean up */
    remove(obj_path);
    if (!keep_asm) remove(asm_path);

    return 0;
}

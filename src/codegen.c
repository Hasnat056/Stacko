#include "codegen.h"
#include <stdarg.h>

/* ---------------------------------------------------------------- helpers */
static void emit(FILE *fp, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vfprintf(fp, fmt, ap); va_end(ap);
    fputc('\n', fp);
}

static int g_label = 0;
static int new_label(void) { return g_label++; }

/* SysV arg registers (first 6) */
static const char *argregs[] = { "rdi","rsi","rdx","rcx","r8","r9" };

/* ---------------------------------------------------------------- symbol table access (re-use from symbol.c)
   We re-declare the global table pointer here via an extern approach.
   Simpler: just walk the AST and use the annotated nodes directly.
   For looking up variable storage, we embed a minimal lookup.
*/

static Symbol *cg_lookup(SymTable *local, const char *name) {
    for (SymTable *t = local ? local : g_global; t; t = t->parent)
        for (int i = 0; i < t->len; i++)
            if (strcmp(t->syms[i]->name, name) == 0) return t->syms[i];
    return NULL;
}

/* ---------------------------------------------------------------- emit variable address */
static void emit_var_addr(FILE *fp, Symbol *s) {
    if (s->is_global || s->kind == SK_ARRAY || s->kind == SK_STR_LIT)
        emit(fp, "    lea rax, [%s]", s->asm_label);
    else
        emit(fp, "    lea rax, [rbp - %ld]", s->offset);
}

static void emit_var_load(FILE *fp, Symbol *s) {
    if (s->by_ref) {
        /* load address from slot, then dereference */
        if (s->is_global)
            emit(fp, "    mov rax, [%s]", s->asm_label);
        else
            emit(fp, "    mov rax, [rbp - %ld]", s->offset);
        /* now rax holds the address; dereference by element type */
        if (elem_size(s->type) == 1)
            emit(fp, "    movzx rax, byte [rax]");
        else
            emit(fp, "    mov rax, [rax]");
    } else if (s->kind == SK_ARRAY || s->type == TY_INT_ARR ||
               s->type == TY_BOOL_ARR || s->type == TY_CHAR_ARR) {
        /* push base address */
        if (s->is_global)
            emit(fp, "    lea rax, [%s]", s->asm_label);
        else
            emit(fp, "    lea rax, [rbp - %ld]", s->offset);
    } else {
        if (s->is_global)
            emit(fp, "    mov rax, [%s]", s->asm_label);
        else
            emit(fp, "    mov rax, [rbp - %ld]", s->offset);
    }
    emit(fp, "    push rax");
}

static void emit_var_store(FILE *fp, Symbol *s) {
    /* value is in rax */
    if (s->by_ref) {
        /* load address from slot into rbx, store rax through it */
        if (s->is_global)
            emit(fp, "    mov rbx, [%s]", s->asm_label);
        else
            emit(fp, "    mov rbx, [rbp - %ld]", s->offset);
        if (elem_size(s->type) == 1)
            emit(fp, "    mov byte [rbx], al");
        else
            emit(fp, "    mov [rbx], rax");
    } else {
        if (s->is_global)
            emit(fp, "    mov [%s], rax", s->asm_label);
        else
            emit(fp, "    mov [rbp - %ld], rax", s->offset);
    }
}

/* ---------------------------------------------------------------- forward declarations */
static void cg_nodes(FILE *fp, Node **nodes, int n, SymTable *local, Symbol *cur_word);
static void cg_node(FILE *fp, Node *nd, SymTable *local, Symbol *cur_word);

/* Recursively collect all N_LOCAL_DECL nodes from a body (including nested blocks)
   and insert them into wlocal with assigned rbp offsets. Skips duplicates. */
static void cg_collect_locals(Node **nodes, int n, SymTable *wlocal, long *offset) {
    for (int i = 0; i < n; i++) {
        Node *b = nodes[i];
        if (b->kind == N_LOCAL_DECL) {
            /* skip if already in scope (e.g. if the same name appears twice) */
            int dup = 0;
            for (int d = 0; d < wlocal->len; d++)
                if (strcmp(wlocal->syms[d]->name, b->name) == 0) { dup = 1; break; }
            if (dup) continue;
            Symbol *ls = arena_alloc(g_arena, sizeof(Symbol));
            ls->name       = b->name;
            ls->type       = b->decl_type;
            ls->elem_type  = b->decl_elem_type;
            ls->array_size = b->decl_array_size;
            ls->kind       = b->decl_array_size ? SK_ARRAY : SK_VAR;
            ls->is_global  = 0;
            int sz = b->decl_array_size
                ? b->decl_array_size * elem_size(b->decl_elem_type ? b->decl_elem_type : b->decl_type)
                : 8;
            *offset += sz;
            ls->offset = *offset;
            DA_PUSH(wlocal->syms, wlocal->len, wlocal->cap, ls, Symbol*);
        }
        /* recurse into nested blocks */
        if (b->kind == N_WORD_DEF) continue; /* nested word defs have their own scope */
        if (b->kind == N_IF) {
            cg_collect_locals(b->then_body, b->nthen, wlocal, offset);
            if (b->else_body) cg_collect_locals(b->else_body, b->nelse, wlocal, offset);
        }
        if (b->kind == N_BEGIN_UNTIL) cg_collect_locals(b->loop_body, b->nloop, wlocal, offset);
        if (b->kind == N_DO_LOOP)     cg_collect_locals(b->loop_body, b->nloop, wlocal, offset);
    }
}

/* ---------------------------------------------------------------- .data / .bss collection */
/* Collected during cg pass */
typedef struct { char *label; char *content; } StrEntry;
static StrEntry *g_strs = NULL;
static int g_nstrs = 0, g_cstrs = 0;

static void collect_strings(Node **nodes, int n);
static void collect_string_node(Node *nd) {
    if (nd->kind == N_PUSH_STR && nd->name) {
        StrEntry e; e.label = nd->name; e.content = nd->sval;
        DA_PUSH(g_strs, g_nstrs, g_cstrs, e, StrEntry);
    }
    if (nd->kind == N_WORD_DEF)   collect_strings(nd->body, nd->nbody);
    if (nd->kind == N_IF) {
        collect_strings(nd->then_body, nd->nthen);
        if (nd->else_body) collect_strings(nd->else_body, nd->nelse);
    }
    if (nd->kind == N_BEGIN_UNTIL) collect_strings(nd->loop_body, nd->nloop);
    if (nd->kind == N_DO_LOOP)    collect_strings(nd->loop_body, nd->nloop);
}
static void collect_strings(Node **nodes, int n) {
    for (int i = 0; i < n; i++) collect_string_node(nodes[i]);
}

/* ---------------------------------------------------------------- runtime prelude (freestanding, raw syscalls) */
static void emit_runtime(FILE *fp) {
    /* _exit0: exit(0) */
    emit(fp, "_exit0:");
    emit(fp, "    mov rax, 60");
    emit(fp, "    xor rdi, rdi");
    emit(fp, "    syscall");

    /* _print_newline */
    emit(fp, "_print_newline:");
    emit(fp, "    push rbp");
    emit(fp, "    mov rbp, rsp");
    emit(fp, "    sub rsp, 16");
    emit(fp, "    mov byte [rbp-1], 10");
    emit(fp, "    mov rax, 1");
    emit(fp, "    mov rdi, 1");
    emit(fp, "    lea rsi, [rbp-1]");
    emit(fp, "    mov rdx, 1");
    emit(fp, "    syscall");
    emit(fp, "    mov rsp, rbp");
    emit(fp, "    pop rbp");
    emit(fp, "    ret");

    /* _print_char: rdi = char value */
    emit(fp, "_print_char:");
    emit(fp, "    push rbp");
    emit(fp, "    mov rbp, rsp");
    emit(fp, "    sub rsp, 16");
    emit(fp, "    mov [rbp-1], dil");
    emit(fp, "    mov rax, 1");
    emit(fp, "    mov rdi, 1");
    emit(fp, "    lea rsi, [rbp-1]");
    emit(fp, "    mov rdx, 1");
    emit(fp, "    syscall");
    emit(fp, "    mov rsp, rbp");
    emit(fp, "    pop rbp");
    emit(fp, "    ret");

    /* _print_bool: rdi = 0/1 */
    emit(fp, "_print_bool:");
    emit(fp, "    push rbp");
    emit(fp, "    mov rbp, rsp");
    emit(fp, "    cmp rdi, 0");
    emit(fp, "    je .pb_false");
    emit(fp, "    mov rax, 1");
    emit(fp, "    mov rdi, 1");
    emit(fp, "    lea rsi, [_s_true]");
    emit(fp, "    mov rdx, 4");
    emit(fp, "    syscall");
    emit(fp, "    jmp .pb_done");
    emit(fp, ".pb_false:");
    emit(fp, "    mov rax, 1");
    emit(fp, "    mov rdi, 1");
    emit(fp, "    lea rsi, [_s_false]");
    emit(fp, "    mov rdx, 5");
    emit(fp, "    syscall");
    emit(fp, ".pb_done:");
    emit(fp, "    pop rbp");
    emit(fp, "    ret");

    /* _print_str: rdi = address of null-terminated char[] */
    emit(fp, "_print_str:");
    emit(fp, "    push rbp");
    emit(fp, "    mov rbp, rsp");
    emit(fp, "    push rbx");
    emit(fp, "    mov rbx, rdi");     /* save base */
    emit(fp, "    xor rdx, rdx");     /* length = 0 */
    emit(fp, ".ps_len:");
    emit(fp, "    cmp byte [rbx + rdx], 0");
    emit(fp, "    je .ps_write");
    emit(fp, "    inc rdx");
    emit(fp, "    jmp .ps_len");
    emit(fp, ".ps_write:");
    emit(fp, "    test rdx, rdx");
    emit(fp, "    jz .ps_done");
    emit(fp, "    mov rax, 1");
    emit(fp, "    mov rdi, 1");
    emit(fp, "    mov rsi, rbx");
    emit(fp, "    syscall");
    emit(fp, ".ps_done:");
    emit(fp, "    pop rbx");
    emit(fp, "    pop rbp");
    emit(fp, "    ret");

    /* _print_int: rdi = int64 to print.
       Writes digits right-to-left into a stack buffer using a decrementing pointer
       so no [base - index] memory expressions are needed (invalid NASM syntax). */
    emit(fp, "_print_int:");
    emit(fp, "    push rbp");
    emit(fp, "    mov rbp, rsp");
    emit(fp, "    sub rsp, 32");     /* 21 bytes max (20 digits + sign) */
    emit(fp, "    push rbx");
    emit(fp, "    push r12");
    emit(fp, "    push r13");
    emit(fp, "    mov rax, rdi");
    emit(fp, "    xor r13, r13");    /* negative flag */
    emit(fp, "    test rax, rax");
    emit(fp, "    jns .pi_pos");
    emit(fp, "    neg rax");
    emit(fp, "    mov r13, 1");
    emit(fp, ".pi_pos:");
    emit(fp, "    lea r12, [rbp - 2]"); /* write pointer, fills right-to-left */
    emit(fp, "    xor rbx, rbx");       /* digit count */
    emit(fp, "    mov r11, 10");
    emit(fp, ".pi_loop:");
    emit(fp, "    xor rdx, rdx");
    emit(fp, "    div r11");
    emit(fp, "    add dl, 48");
    emit(fp, "    mov [r12], dl");   /* store digit at current pointer */
    emit(fp, "    dec r12");         /* move pointer left */
    emit(fp, "    inc rbx");
    emit(fp, "    test rax, rax");
    emit(fp, "    jnz .pi_loop");
    /* r12 now points one before the MSD; [r12+1] is MSD */
    emit(fp, "    lea rsi, [r12 + 1]");
    emit(fp, "    mov rdx, rbx");
    emit(fp, "    test r13, r13");
    emit(fp, "    jz .pi_write");
    emit(fp, "    dec rsi");             /* prepend '-' */
    emit(fp, "    mov byte [rsi], 45");
    emit(fp, "    inc rdx");
    emit(fp, ".pi_write:");
    emit(fp, "    mov rax, 1");
    emit(fp, "    mov rdi, 1");
    emit(fp, "    syscall");
    emit(fp, "    pop r13");
    emit(fp, "    pop r12");
    emit(fp, "    pop rbx");
    emit(fp, "    mov rsp, rbp");
    emit(fp, "    pop rbp");
    emit(fp, "    ret");

    /* _read_int: reads a line, parses signed integer, returns in rax */
    emit(fp, "_read_int:");
    emit(fp, "    push rbp");
    emit(fp, "    mov rbp, rsp");
    emit(fp, "    sub rsp, 32");
    emit(fp, "    push rbx");
    emit(fp, "    push r12");
    emit(fp, "    push r13");
    emit(fp, "    xor r12, r12");   /* accumulator */
    emit(fp, "    xor r13, r13");   /* negative flag */
    emit(fp, ".ri_loop:");
    emit(fp, "    lea rsi, [rbp-1]");
    emit(fp, "    mov rax, 0");     /* read(0,buf,1) */
    emit(fp, "    mov rdi, 0");
    emit(fp, "    mov rdx, 1");
    emit(fp, "    syscall");
    emit(fp, "    test rax, rax");
    emit(fp, "    jle .ri_done");
    emit(fp, "    movzx rbx, byte [rbp-1]");
    emit(fp, "    cmp rbx, 10");    /* newline */
    emit(fp, "    je .ri_done");
    emit(fp, "    cmp rbx, 13");    /* CR */
    emit(fp, "    je .ri_loop");
    emit(fp, "    cmp rbx, 45");    /* '-' */
    emit(fp, "    jne .ri_digit");
    emit(fp, "    mov r13, 1");
    emit(fp, "    jmp .ri_loop");
    emit(fp, ".ri_digit:");
    emit(fp, "    cmp rbx, 48");
    emit(fp, "    jl .ri_loop");    /* skip non-digits */
    emit(fp, "    cmp rbx, 57");
    emit(fp, "    jg .ri_done");
    emit(fp, "    sub rbx, 48");
    emit(fp, "    imul r12, r12, 10");
    emit(fp, "    add r12, rbx");
    emit(fp, "    jmp .ri_loop");
    emit(fp, ".ri_done:");
    emit(fp, "    test r13, r13");
    emit(fp, "    jz .ri_ret");
    emit(fp, "    neg r12");
    emit(fp, ".ri_ret:");
    emit(fp, "    mov rax, r12");
    emit(fp, "    pop r13");
    emit(fp, "    pop r12");
    emit(fp, "    pop rbx");
    emit(fp, "    mov rsp, rbp");
    emit(fp, "    pop rbp");
    emit(fp, "    ret");

    /* _read_char: reads one byte, returns in rax */
    emit(fp, "_read_char:");
    emit(fp, "    push rbp");
    emit(fp, "    mov rbp, rsp");
    emit(fp, "    sub rsp, 8");
    emit(fp, "    mov rax, 0");
    emit(fp, "    mov rdi, 0");
    emit(fp, "    lea rsi, [rbp-1]");
    emit(fp, "    mov rdx, 1");
    emit(fp, "    syscall");
    emit(fp, "    movzx rax, byte [rbp-1]");
    emit(fp, "    mov rsp, rbp");
    emit(fp, "    pop rbp");
    emit(fp, "    ret");
}

/* ---------------------------------------------------------------- emit print based on type */
static void emit_print_value(FILE *fp, Type t) {
    emit(fp, "    pop rdi");
    switch (t) {
        case TY_INT:      emit(fp, "    call _print_int");  break;
        case TY_BOOL:     emit(fp, "    call _print_bool"); break;
        case TY_CHAR:     emit(fp, "    call _print_char"); break;
        case TY_CHAR_ARR: emit(fp, "    call _print_str");  break;
        case TY_FLOAT:
            fprintf(stderr, "error: float code generation not yet implemented\n");
            exit(1);
        default:
            emit(fp, "    call _print_int");
            break;
    }
}

static void emit_print(FILE *fp, Type t) {
    emit_print_value(fp, t);   /* . — no newline */
}

static void emit_print_nl(FILE *fp, Type t) {
    emit_print_value(fp, t);
    emit(fp, "    call _print_newline");  /* .. — with newline */
}

/* ---------------------------------------------------------------- cg_node */
static void cg_node(FILE *fp, Node *nd, SymTable *local, Symbol *cur_word) {
    switch (nd->kind) {

    case N_PUSH_INT:
        emit(fp, "    mov rax, %ld", nd->ival);
        emit(fp, "    push rax");
        break;

    case N_PUSH_BOOL:
        emit(fp, "    mov rax, %ld", nd->ival);
        emit(fp, "    push rax");
        break;

    case N_PUSH_CHAR:
        emit(fp, "    mov rax, %ld", nd->ival);
        emit(fp, "    push rax");
        break;

    case N_PUSH_STR:
        emit(fp, "    lea rax, [%s]", nd->name);
        emit(fp, "    push rax");
        break;

    case N_PUSH_FLOAT:
        fprintf(stderr, "line %d: error: float code generation not yet implemented\n", nd->line);
        exit(1);

    case N_BINOP: {
        emit(fp, "    pop rbx");   /* right operand */
        emit(fp, "    pop rax");   /* left operand */
        switch (nd->op) {
            case T_PLUS:    emit(fp, "    add rax, rbx"); break;
            case T_MINUS:   emit(fp, "    sub rax, rbx"); break;
            case T_STAR:    emit(fp, "    imul rax, rbx"); break;
            case T_SLASH:   emit(fp, "    cqo"); emit(fp, "    idiv rbx"); break;
            case T_PERCENT: emit(fp, "    cqo"); emit(fp, "    idiv rbx"); emit(fp, "    mov rax, rdx"); break;
            case T_EQ:
                emit(fp, "    cmp rax, rbx");
                emit(fp, "    sete al");
                emit(fp, "    movzx rax, al");
                break;
            case T_LT:
                emit(fp, "    cmp rax, rbx");
                emit(fp, "    setl al");
                emit(fp, "    movzx rax, al");
                break;
            case T_GT:
                emit(fp, "    cmp rax, rbx");
                emit(fp, "    setg al");
                emit(fp, "    movzx rax, al");
                break;
            default: break;
        }
        emit(fp, "    push rax");
        break;
    }

    case N_STACKOP:
        switch (nd->op) {
            case T_DUP:
                emit(fp, "    pop rax");
                emit(fp, "    push rax");
                emit(fp, "    push rax");
                break;
            case T_DROP:
                emit(fp, "    pop rax");
                break;
            case T_SWAP:
                emit(fp, "    pop rax");
                emit(fp, "    pop rbx");
                emit(fp, "    push rax");
                emit(fp, "    push rbx");
                break;
            default: break;
        }
        break;

    case N_PRINT:
        emit_print(fp, nd->print_type);
        break;

    case N_PRINT_NL:
        emit_print_nl(fp, nd->print_type);
        break;

    case N_LOAD: {
        Symbol *s = cg_lookup(local, nd->name);
        if (s) {
            emit_var_load(fp, s);
        } else if (strcmp(nd->name, "i") == 0) {
            /* built-in do/loop counter (only if no user-declared 'i' in scope) */
            emit(fp, "    push qword [_do_i]");
        } else {
            fprintf(stderr, "codegen: unknown '%s'\n", nd->name); exit(1);
        }
        break;
    }

    case N_STORE: {
        Symbol *s = cg_lookup(local, nd->name);
        if (!s) { fprintf(stderr, "codegen: unknown '%s'\n", nd->name); exit(1); }
        emit(fp, "    pop rax");
        emit_var_store(fp, s);
        break;
    }

    case N_ADDROF: {
        Symbol *s = cg_lookup(local, nd->name);
        if (!s) { fprintf(stderr, "codegen: unknown '@%s'\n", nd->name); exit(1); }
        emit_var_addr(fp, s);
        emit(fp, "    push rax");
        break;
    }

    case N_ARR_READ: {
        emit(fp, "    pop rcx");   /* index */
        emit(fp, "    pop rax");   /* base address */
        /* element size determined by node — we use 8-byte by default;
           for char arrays the base address carries element type info.
           Since we don't annotate ARR_READ with elem type here, check the
           symbol if available. Simple heuristic: always 8-byte (safe for int/bool),
           char arrays lose precision but the symbol checker flags mismatches. */
        /* For char: codegen uses byte [rax + rcx*1], otherwise [rax + rcx*8] */
        /* We tag the elem type on the ARR_READ node in the type checker via print_type field reuse */
        if (nd->print_type == TY_CHAR) {
            emit(fp, "    movzx rax, byte [rax + rcx]");
        } else {
            emit(fp, "    mov rax, [rax + rcx*8]");
        }
        emit(fp, "    push rax");
        break;
    }

    case N_ARR_WRITE: {
        emit(fp, "    pop rcx");   /* index */
        emit(fp, "    pop rbx");   /* base address */
        emit(fp, "    pop rax");   /* value */
        if (nd->print_type == TY_CHAR) {
            emit(fp, "    mov byte [rbx + rcx], al");
        } else {
            emit(fp, "    mov [rbx + rcx*8], rax");
        }
        break;
    }

    case N_INPUT:
        if (nd->op == T_INPUTI) emit(fp, "    call _read_int");
        else                    emit(fp, "    call _read_char");
        emit(fp, "    push rax");
        break;

    case N_GLOBAL_DECL:
    case N_LOCAL_DECL:
        /* storage allocated in .bss / frame; no runtime code */
        break;

    case N_WORD_DEF: {
        Symbol *ws = cg_lookup(g_global, nd->name);

        /* Rebuild wlocal from word params + all nested locals */
        SymTable *wlocal = arena_alloc(g_arena, sizeof(SymTable));
        memset(wlocal, 0, sizeof(SymTable));
        wlocal->parent = g_global;
        long offset = 0;
        for (int i = 0; i < nd->nparams; i++) {
            Symbol *ps = arena_alloc(g_arena, sizeof(Symbol));
            ps->name      = nd->params[i].name;
            ps->type      = nd->params[i].type;
            ps->kind      = SK_VAR;
            ps->is_global = 0;
            ps->by_ref    = nd->params[i].by_ref;
            offset += 8;
            ps->offset    = offset;
            DA_PUSH(wlocal->syms, wlocal->len, wlocal->cap, ps, Symbol*);
        }
        /* recursively add all local decls from the body (including nested blocks) */
        cg_collect_locals(nd->body, nd->nbody, wlocal, &offset);
        (void)ws;
        long frame = (offset + 15) & ~15L; /* align to 16 */

        emit(fp, "_%s:", nd->name);
        emit(fp, "    push rbp");
        emit(fp, "    mov rbp, rsp");
        if (frame > 0) emit(fp, "    sub rsp, %ld", frame);

        /* spill incoming arg registers to frame slots */
        int nreg = nd->nparams < 6 ? nd->nparams : 6;
        for (int i = 0; i < nreg; i++) {
            Symbol *ps = wlocal->syms[i];
            emit(fp, "    mov [rbp - %ld], %s", ps->offset, argregs[i]);
        }

        if (nd->body_is_operator) {
            /* fold word: inline operator body for each pending stack item */
            /* body has exactly 1 operator node */
            /* fold_n is set on the N_CALL node, not here; for the definition
               we just emit the word body as a regular function for non-fold calls */
            /* Fold words are emitted INLINE at the call site — see N_CALL handler.
               We still emit the function for completeness / non-fold calls. */
            cg_nodes(fp, nd->body, nd->nbody, wlocal, ws);
        } else {
            cg_nodes(fp, nd->body, nd->nbody, wlocal, ws);
        }

        /* epilogue */
        emit(fp, "    mov rsp, rbp");
        emit(fp, "    pop rbp");
        emit(fp, "    ret");
        emit(fp, "");
        break;
    }

    case N_CALL: {
        Symbol *ws = cg_lookup(local, nd->name);
        if (!ws) { fprintf(stderr, "codegen: unknown word '%s'\n", nd->name); exit(1); }

        if (ws->body_is_operator) {
            /* Fold/implicit-loop: unroll inline at call site */
            /* Arguments are already on the operand stack (pushed before call).
               fold_n = number of items consumed. */
            int N = nd->fold_n > 0 ? nd->fold_n : 0;
            if (N <= 0) break; /* nothing to do */
            /* Get the single body node (the operator) */
            Symbol *wdef_sym = cg_lookup(g_global, nd->name);
            /* We need the word's body — retrieve from g_global symbol.
               The symbol doesn't store the Node* directly; we walk the top-level
               nodes for the word def. Simpler: just emit N-1 (binary) or N (unary) copies. */
            /* Determine arity from body_operator: we look at the call node's annotated fold */
            /* The body op is stored on the N_WORD_DEF; we re-scan the program... */
            /* Simplification: emit N-1 ADD-style ops inline.
               For correct operator, we need the symbol to store the op token.
               For now, store the body_op on the word symbol (we add it in codegen). */
            /* We cheat: emit a call to the word function N-1 times or just call it once
               (since the function processes the full stack). Actually that won't work.
               Let's emit it inline: pop two, op, push, loop. */
            /* For fold with binary op: emit N-1 iterations of: pop rbx / pop rax / op / push rax */
            if (wdef_sym && wdef_sym->body_is_operator) {
                /* We stored the body op in wdef_sym->ret_type as a hack? No.
                   Let's use a different field. We'll store body_op in the global Symbol.
                   For now emit a call to the function, treating it as consuming 2 values. */
                /* Actually: for a fold word, call it once per application.
                   Stack after fold should have 1 item. Emit N-1 calls. */
                for (int fi = 1; fi < N; fi++) {
                    /* pop two values, call word(a,b), push result */
                    emit(fp, "    pop %s", argregs[1]);   /* second arg */
                    emit(fp, "    pop %s", argregs[0]);   /* first arg */
                    emit(fp, "    call _%s", nd->name);
                    emit(fp, "    push rax");
                }
            }
            break;
        }

        /* normal word call */
        if (nd->bracket_args) {
            /* emit each argument expression, then pop into registers */
            for (int i = 0; i < nd->nbracket_args; i++) {
                Arg *a = &nd->bracket_args[i];
                if (a->by_ref) {
                    /* push address */
                    Symbol *s = cg_lookup(local, a->expr->name);
                    if (s) {
                        emit_var_addr(fp, s);
                        emit(fp, "    push rax");
                    }
                } else {
                    cg_node(fp, a->expr, local, cur_word);
                }
            }
            /* pop into registers (in reverse) */
            int nr = nd->nbracket_args < 6 ? nd->nbracket_args : 6;
            for (int i = nr-1; i >= 0; i--)
                emit(fp, "    pop %s", argregs[i]);
        } else {
            /* stack-style: args already on stack, pop into regs */
            int nr = ws->nparams < 6 ? ws->nparams : 6;
            for (int i = nr-1; i >= 0; i--)
                emit(fp, "    pop %s", argregs[i]);
        }
        emit(fp, "    call _%s", nd->name);
        if (ws->ret_type != TY_VOID)
            emit(fp, "    push rax");
        break;
    }

    case N_IF: {
        int lbl = new_label();
        emit(fp, "    pop rax");
        emit(fp, "    cmp rax, 0");
        if (nd->else_body)
            emit(fp, "    je .else_%d", lbl);
        else
            emit(fp, "    je .end_%d", lbl);
        cg_nodes(fp, nd->then_body, nd->nthen, local, cur_word);
        if (nd->else_body) {
            emit(fp, "    jmp .end_%d", lbl);
            emit(fp, ".else_%d:", lbl);
            cg_nodes(fp, nd->else_body, nd->nelse, local, cur_word);
        }
        emit(fp, ".end_%d:", lbl);
        break;
    }

    case N_BEGIN_UNTIL: {
        int lbl = new_label();
        emit(fp, ".begin_%d:", lbl);
        cg_nodes(fp, nd->loop_body, nd->nloop, local, cur_word);
        emit(fp, "    pop rax");
        emit(fp, "    cmp rax, 0");
        emit(fp, "    je .begin_%d", lbl);
        break;
    }

    case N_DO_LOOP: {
        /* before 'do': stack has hi (limit) then lo (start) on top */
        int lbl = new_label();
        emit(fp, "    pop rax");           /* start */
        emit(fp, "    mov [_do_i], rax");  /* i = start */
        emit(fp, "    pop rbx");           /* limit */
        emit(fp, "    mov [_do_lim], rbx");
        emit(fp, ".do_%d:", lbl);
        emit(fp, "    mov rax, [_do_i]");
        emit(fp, "    cmp rax, [_do_lim]");
        emit(fp, "    jge .doend_%d", lbl);
        cg_nodes(fp, nd->loop_body, nd->nloop, local, cur_word);
        emit(fp, "    inc qword [_do_i]");
        emit(fp, "    jmp .do_%d", lbl);
        emit(fp, ".doend_%d:", lbl);
        break;
    }

    case N_RET: {
        if (nd->ret_is_writeback) {
            /* result is on stack; by-ref param address is in the first param's slot */
            emit(fp, "    pop rax");         /* result */
            if (cur_word && cur_word->nparams > 0) {
                /* find first by-ref param */
                for (int i = 0; i < cur_word->nparams; i++) {
                    if (cur_word->params[i].by_ref) {
                        /* its address is in [rbp - offset] */
                        /* We need the param's rbp-offset.
                           It's at argregs[i] spilled to [rbp-(i+1)*8] */
                        emit(fp, "    mov rbx, [rbp - %d]", (i+1)*8);
                        emit(fp, "    mov [rbx], rax");
                        break;
                    }
                }
            }
        } else if (nd->ret_name) {
            /* load return variable into rax */
            Symbol *s = cg_lookup(local, nd->ret_name);
            if (s) {
                if (s->is_global)
                    emit(fp, "    mov rax, [%s]", s->asm_label);
                else
                    emit(fp, "    mov rax, [rbp - %ld]", s->offset);
            }
        }
        emit(fp, "    mov rsp, rbp");
        emit(fp, "    pop rbp");
        emit(fp, "    ret");
        break;
    }

    case N_EOF_MARKER: break;
    default: break;
    }
}

static void cg_nodes(FILE *fp, Node **nodes, int n, SymTable *local, Symbol *cur_word) {
    for (int i = 0; i < n; i++) cg_node(fp, nodes[i], local, cur_word);
}

/* ---------------------------------------------------------------- collect globals for .bss/.data */

/* Recursively gather every N_GLOBAL_DECL from the whole AST into a flat list.
   var inside a word body is still a global per the language spec, but those
   nodes are nested inside N_WORD_DEF bodies rather than at the top level. */
static void collect_globals(Node **nodes, int n, Node ***out, int *olen, int *ocap) {
    for (int i = 0; i < n; i++) {
        Node *nd = nodes[i];
        if (nd->kind == N_GLOBAL_DECL) {
            /* deduplicate by name (same var may be declared in multiple word bodies) */
            int dup = 0;
            for (int d = 0; d < *olen; d++)
                if (strcmp((*out)[d]->name, nd->name) == 0) { dup = 1; break; }
            if (!dup) { DA_PUSH(*out, *olen, *ocap, nd, Node*); }
        }
        if (nd->kind == N_WORD_DEF)
            collect_globals(nd->body, nd->nbody, out, olen, ocap);
        if (nd->kind == N_IF) {
            collect_globals(nd->then_body, nd->nthen, out, olen, ocap);
            if (nd->else_body) collect_globals(nd->else_body, nd->nelse, out, olen, ocap);
        }
        if (nd->kind == N_BEGIN_UNTIL) collect_globals(nd->loop_body, nd->nloop, out, olen, ocap);
        if (nd->kind == N_DO_LOOP)     collect_globals(nd->loop_body, nd->nloop, out, olen, ocap);
    }
}

static void emit_globals(FILE *fp, NodeList *nl) {
    Node **gdecls = NULL; int glen = 0, gcap = 0;
    collect_globals(nl->data, nl->len, &gdecls, &glen, &gcap);

    emit(fp, "section .bss");
    emit(fp, "    _do_i:   resq 1");
    emit(fp, "    _do_lim: resq 1");
    for (int i = 0; i < glen; i++) {
        Node *nd = gdecls[i];
        if (nd->decl_has_init) continue; /* goes in .data */
        if (nd->decl_array_size > 0) {
            int esz = (nd->decl_elem_type == TY_CHAR) ? 1 : 8;
            if (esz == 1)
                emit(fp, "    _g_%s: resb %d", nd->name, nd->decl_array_size);
            else
                emit(fp, "    _g_%s: resq %d", nd->name, nd->decl_array_size);
        } else {
            emit(fp, "    _g_%s: resq 1", nd->name);
        }
    }
}

static void emit_data(FILE *fp, NodeList *nl) {
    Node **gdecls = NULL; int glen = 0, gcap = 0;
    collect_globals(nl->data, nl->len, &gdecls, &glen, &gcap);

    emit(fp, "section .data");
    emit(fp, "    _s_true:  db 'true'");
    emit(fp, "    _s_false: db 'false'");
    /* initialized globals */
    for (int i = 0; i < glen; i++) {
        Node *nd = gdecls[i];
        if (!nd->decl_has_init) continue;
        if (nd->decl_init_sval)
            emit(fp, "    _g_%s: db \"%s\", 0", nd->name, nd->decl_init_sval);
        else
            emit(fp, "    _g_%s: dq %ld", nd->name, nd->decl_init_ival);
    }
    /* string literals */
    for (int i = 0; i < g_nstrs; i++) {
        /* escape the string for NASM output */
        fprintf(fp, "    %s: db ", g_strs[i].label);
        const char *s = g_strs[i].content;
        int first = 1;
        while (*s) {
            if (!first) fprintf(fp, ", ");
            first = 0;
            unsigned char c = (unsigned char)*s++;
            if (c == '\n') fprintf(fp, "10");
            else if (c == '\t') fprintf(fp, "9");
            else if (c == '"' || c == '\'') fprintf(fp, "%d", c);
            else fprintf(fp, "'%c'", c);
        }
        fprintf(fp, ", 0\n");
    }
}

/* ---------------------------------------------------------------- public entry */
void codegen(const NodeList *nl, FILE *fp, Arena *arena) {
    (void)arena;
    g_strs  = NULL; g_nstrs = 0; g_cstrs = 0;
    collect_strings(nl->data, nl->len);

    emit(fp, "bits 64");
    emit(fp, "default rel");
    emit(fp, "global _start");
    emit(fp, "");

    emit_data(fp, (NodeList*)nl);
    emit(fp, "");
    emit_globals(fp, (NodeList*)nl);
    emit(fp, "");

    emit(fp, "section .text");
    emit(fp, "");

    /* runtime prelude */
    emit_runtime(fp);
    emit(fp, "");

    /* word definitions */
    for (int i = 0; i < nl->len; i++) {
        Node *nd = nl->data[i];
        if (nd->kind == N_WORD_DEF)
            cg_node(fp, nd, g_global, NULL);
    }

    /* _start: top-level statements */
    emit(fp, "_start:");
    for (int i = 0; i < nl->len; i++) {
        Node *nd = nl->data[i];
        if (nd->kind != N_WORD_DEF)
            cg_node(fp, nd, g_global, NULL);
    }
    emit(fp, "    call _exit0");
}

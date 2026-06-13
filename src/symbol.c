#include "symbol.h"
#include <stdarg.h>

/* ---------------------------------------------------------------- helpers */
static void sem_error(int line, const char *fmt, ...) {
    va_list ap;
    fprintf(stderr, "line %d: error: ", line);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
    exit(1);
}

/* ---------------------------------------------------------------- SymTable */
static SymTable *st_new(Arena *a, SymTable *parent) {
    SymTable *s = arena_alloc(a, sizeof(SymTable));
    s->parent = parent;
    return s;
}

static Symbol *st_lookup_local(SymTable *st, const char *name) {
    for (int i = 0; i < st->len; i++)
        if (strcmp(st->syms[i]->name, name) == 0) return st->syms[i];
    return NULL;
}

static Symbol *st_lookup(SymTable *st, const char *name) {
    for (SymTable *t = st; t; t = t->parent) {
        Symbol *s = st_lookup_local(t, name);
        if (s) return s;
    }
    return NULL;
}

static Symbol *st_insert(SymTable *st, Symbol *sym, Arena *a) {
    if (st_lookup_local(st, sym->name))
        sem_error(0, "duplicate symbol '%s'", sym->name);
    DA_PUSH(st->syms, st->len, st->cap, sym, Symbol*);
    (void)a;
    return sym;
}

/* ---------------------------------------------------------------- abstract type stack */
typedef struct { Type *data; int len; int cap; } TypeStack;

static void ts_push(TypeStack *ts, Type t) { DA_PUSH(ts->data, ts->len, ts->cap, t, Type); }
static Type ts_pop(TypeStack *ts, int line) {
    if (ts->len == 0) sem_error(line, "stack underflow");
    return ts->data[--ts->len];
}
static Type ts_peek(TypeStack *ts, int line) {
    if (ts->len == 0) sem_error(line, "stack underflow (peek)");
    return ts->data[ts->len-1];
}

/* ---------------------------------------------------------------- string literal counter */
static int g_str_cnt = 0;

/* ---------------------------------------------------------------- globals used across passes */
SymTable *g_global;
Arena    *g_arena;

/* ---------------------------------------------------------------- pass 1: collect signatures */
static void collect_globals(NodeList *nl);
static void collect_word(Node *n);

static void collect_globals(NodeList *nl) {
    for (int i = 0; i < nl->len; i++) {
        Node *n = nl->data[i];
        if (n->kind == N_GLOBAL_DECL) {
            Symbol *s = arena_alloc(g_arena, sizeof(Symbol));
            s->name       = n->name;
            s->is_global  = 1;
            s->type       = n->decl_type;
            s->elem_type  = n->decl_elem_type;
            s->array_size = n->decl_array_size;
            s->kind       = n->decl_array_size ? SK_ARRAY : SK_VAR;
            /* assign asm label */
            char buf[128];
            snprintf(buf, sizeof(buf), "_g_%s", n->name);
            s->asm_label = arena_strdup(g_arena, buf);
            st_insert(g_global, s, g_arena);
        } else if (n->kind == N_WORD_DEF) {
            collect_word(n);
        }
    }
}

static void collect_word(Node *n) {
    if (st_lookup_local(g_global, n->name))
        sem_error(n->line, "duplicate word '%s'", n->name);
    Symbol *s = arena_alloc(g_arena, sizeof(Symbol));
    s->name             = n->name;
    s->kind             = SK_WORD;
    s->type             = TY_VOID;
    s->params           = n->params;
    s->nparams          = n->nparams;
    s->ret_type         = n->ret_type;
    s->body_is_operator = n->body_is_operator;
    st_insert(g_global, s, g_arena);
    /* also collect any var decls inside the word body (var is always global) */
    for (int i = 0; i < n->nbody; i++) {
        Node *b = n->body[i];
        if (b->kind == N_GLOBAL_DECL) {
            Symbol *vs = arena_alloc(g_arena, sizeof(Symbol));
            vs->name       = b->name;
            vs->is_global  = 1;
            vs->type       = b->decl_type;
            vs->elem_type  = b->decl_elem_type;
            vs->array_size = b->decl_array_size;
            vs->kind       = b->decl_array_size ? SK_ARRAY : SK_VAR;
            char buf[128];
            snprintf(buf, sizeof(buf), "_g_%s", b->name);
            vs->asm_label = arena_strdup(g_arena, buf);
            if (!st_lookup_local(g_global, vs->name))
                st_insert(g_global, vs, g_arena);
        }
    }
}

/* ---------------------------------------------------------------- by-ref inference
   Scan all N_CALL nodes in the entire program and set param->by_ref on matching symbols.
   Rule: if ANY call site passes @arg for a given param, ALL calls must → enforce consistency.
*/
static void infer_by_ref_in_nodes(Node **nodes, int n);
static void infer_call(Node *call);

static void infer_by_ref_in_nodes(Node **nodes, int n) {
    for (int i = 0; i < n; i++) {
        Node *nd = nodes[i];
        if (nd->kind == N_CALL) infer_call(nd);
        /* recurse into bodies */
        if (nd->kind == N_WORD_DEF)      infer_by_ref_in_nodes(nd->body, nd->nbody);
        if (nd->kind == N_IF) {
            infer_by_ref_in_nodes(nd->then_body, nd->nthen);
            if (nd->else_body) infer_by_ref_in_nodes(nd->else_body, nd->nelse);
        }
        if (nd->kind == N_BEGIN_UNTIL)   infer_by_ref_in_nodes(nd->loop_body, nd->nloop);
        if (nd->kind == N_DO_LOOP)       infer_by_ref_in_nodes(nd->loop_body, nd->nloop);
    }
}

static void infer_call(Node *call) {
    if (!call->bracket_args || call->nbracket_args == 0) return;
    Symbol *ws = st_lookup(g_global, call->name);
    if (!ws || ws->kind != SK_WORD) return;
    for (int i = 0; i < call->nbracket_args && i < ws->nparams; i++) {
        int by_ref = call->bracket_args[i].by_ref;
        if (ws->params[i].by_ref && !by_ref)
            sem_error(call->line,
                "parameter '%s' of word '%s' is sometimes passed by value, sometimes by reference",
                ws->params[i].name, call->name);
        if (!ws->params[i].by_ref && by_ref)
            ws->params[i].by_ref = 1;
    }
}

/* ---------------------------------------------------------------- pass 2: type check */
static void check_nodes(Node **nodes, int n, SymTable *local, TypeStack *ts, Symbol *cur_word);

static void check_node(Node *nd, SymTable *local, TypeStack *ts, Symbol *cur_word) {
    int line = nd->line;

    switch (nd->kind) {

    case N_PUSH_INT:   ts_push(ts, TY_INT);  break;
    case N_PUSH_BOOL:  ts_push(ts, TY_BOOL); break;
    case N_PUSH_CHAR:  ts_push(ts, TY_CHAR); break;
    case N_PUSH_FLOAT: ts_push(ts, TY_FLOAT); break; /* will error in codegen */
    case N_PUSH_STR: {
        /* assign a label to this string literal */
        char buf[64];
        snprintf(buf, sizeof(buf), "_str%d", g_str_cnt++);
        nd->sval = nd->sval; /* keep content */
        /* store label in name field */
        nd->name = arena_strdup(g_arena, buf);
        /* insert as SK_STR_LIT symbol so codegen can find it */
        Symbol *ss = arena_alloc(g_arena, sizeof(Symbol));
        ss->name      = nd->name;
        ss->kind      = SK_STR_LIT;
        ss->type      = TY_CHAR_ARR;
        ss->elem_type = TY_CHAR;
        ss->asm_label = nd->name;
        /* store content on symbol for codegen */
        ss->params = NULL; /* reuse sval via a hack: store in asm_label */
        /* We'll just emit it from the node's sval in codegen */
        st_insert(g_global, ss, g_arena);
        ts_push(ts, TY_CHAR_ARR);
        break;
    }

    case N_BINOP: {
        Type b = ts_pop(ts, line);
        Type a = ts_pop(ts, line);
        (void)a; (void)b;
        /* comparisons → bool; arithmetic → int */
        TokenType op = nd->op;
        if (op == T_EQ || op == T_LT || op == T_GT)
            ts_push(ts, TY_BOOL);
        else
            ts_push(ts, TY_INT);
        break;
    }

    case N_STACKOP:
        switch (nd->op) {
            case T_DUP: {
                Type t = ts_peek(ts, line);
                ts_push(ts, t);
                break;
            }
            case T_DROP: ts_pop(ts, line); break;
            case T_SWAP: {
                Type b = ts_pop(ts, line);
                Type a = ts_pop(ts, line);
                ts_push(ts, b);
                ts_push(ts, a);
                break;
            }
            default: break;
        }
        break;

    case N_PRINT:
    case N_PRINT_NL: {
        Type t = ts_pop(ts, line);
        nd->print_type = t;
        break;
    }

    case N_LOAD: {
        /* 'i' inside a do/loop is a built-in int */
        if (strcmp(nd->name, "i") == 0) { ts_push(ts, TY_INT); break; }
        Symbol *s = st_lookup(local, nd->name);
        if (!s) sem_error(line, "undeclared variable '%s'", nd->name);
        if (s->kind == SK_ARRAY || s->type == TY_INT_ARR ||
            s->type == TY_BOOL_ARR || s->type == TY_CHAR_ARR) {
            /* loading an array name pushes its base address */
            ts_push(ts, s->type);
        } else if (s->kind == SK_WORD) {
            sem_error(line, "'%s' is a word, not a variable", nd->name);
        } else {
            /* by-ref param: dereferenced load pushes the underlying type */
            if (s->kind == SK_VAR && s->params /* hack: by_ref stored on param */) {
                ts_push(ts, s->type);
            } else {
                ts_push(ts, s->type);
            }
        }
        break;
    }

    case N_STORE: {
        Type val = ts_pop(ts, line);
        Symbol *s = st_lookup(local, nd->name);
        if (!s) sem_error(line, "undeclared variable '%s'", nd->name);
        (void)val; /* relaxed: accept any type for now */
        break;
    }

    case N_ADDROF: {
        Symbol *s = st_lookup(local, nd->name);
        if (!s) sem_error(line, "undeclared variable '%s'", nd->name);
        ts_push(ts, TY_INT); /* address is pointer-sized int */
        break;
    }

    case N_ARR_READ: {
        /* stack: (array_base idx -- elem) */
        Type idx = ts_pop(ts, line);
        Type arr = ts_pop(ts, line);
        (void)idx;
        Type elem = elem_type(arr);
        if (elem == TY_UNKNOWN) sem_error(line, "@ requires an array type on stack");
        ts_push(ts, elem);
        break;
    }

    case N_ARR_WRITE: {
        /* stack: (value array_base idx -- ) */
        ts_pop(ts, line); /* idx */
        ts_pop(ts, line); /* array base */
        ts_pop(ts, line); /* value */
        break;
    }

    case N_INPUT:
        if (nd->op == T_INPUTI) ts_push(ts, TY_INT);
        else                    ts_push(ts, TY_CHAR);
        break;

    case N_GLOBAL_DECL:
        /* already collected in pass 1; nothing to do at runtime */
        break;

    case N_LOCAL_DECL: {
        Symbol *s = arena_alloc(g_arena, sizeof(Symbol));
        s->name       = nd->name;
        s->type       = nd->decl_type;
        s->elem_type  = nd->decl_elem_type;
        s->array_size = nd->decl_array_size;
        s->kind       = nd->decl_array_size ? SK_ARRAY : SK_VAR;
        s->is_global  = 0;
        /* offset assignment happens during word frame layout */
        if (st_lookup_local(local, s->name))
            sem_error(line, "duplicate local '%s'", s->name);
        DA_PUSH(local->syms, local->len, local->cap, s, Symbol*);
        break;
    }

    case N_WORD_DEF: {
        Symbol *wsym = st_lookup(g_global, nd->name);
        /* build local scope: params first */
        SymTable *wlocal = st_new(g_arena, g_global);
        long offset = 0;
        for (int i = 0; i < nd->nparams; i++) {
            Symbol *ps = arena_alloc(g_arena, sizeof(Symbol));
            ps->name      = nd->params[i].name;
            ps->type      = nd->params[i].type;
            ps->kind      = SK_VAR;
            ps->is_global = 0;
            ps->by_ref    = nd->params[i].by_ref; /* set by pass-1 by-ref inference */
            offset += 8;
            ps->offset = offset;
            DA_PUSH(wlocal->syms, wlocal->len, wlocal->cap, ps, Symbol*);
        }
        /* check body */
        TypeStack wts = {0};
        check_nodes(nd->body, nd->nbody, wlocal, &wts, wsym);
        /* check return */
        if (nd->ret_type != TY_VOID && !nd->body_is_operator) {
            /* verify there's a ret somewhere — simplified: just note it */
        }
        /* frame layout: assign offsets to locals (any SK_VAR in wlocal added during check) */
        for (int i = 0; i < wlocal->len; i++) {
            Symbol *ls = wlocal->syms[i];
            if (ls->offset == 0 && !ls->is_global) {
                offset += (ls->array_size ? (long)ls->array_size * elem_size(ls->elem_type) : 8);
                ls->offset = offset;
            }
        }
        if (wsym) wsym->frame_size = (int)offset;
        break;
    }

    case N_CALL: {
        Symbol *ws = st_lookup(local, nd->name);
        if (!ws) sem_error(line, "undeclared word '%s'", nd->name);
        if (ws->kind != SK_WORD) sem_error(line, "'%s' is not a word", nd->name);

        if (ws->body_is_operator) {
            /* fold word: consume all stack items of matching type */
            int n_items = ts->len;
            nd->fold_n = n_items;
            /* clear the abstract stack */
            ts->len = 0;
            /* push result type */
            if (ws->ret_type != TY_VOID) ts_push(ts, ws->ret_type);
        } else if (nd->bracket_args) {
            /* bracket-style: push each arg type */
            TypeStack tmp = {0};
            for (int i = 0; i < nd->nbracket_args; i++) {
                TypeStack sub = {0};
                check_node(nd->bracket_args[i].expr, local, &sub, cur_word);
                if (sub.len > 0) ts_push(&tmp, sub.data[sub.len-1]);
            }
            if (ws->ret_type != TY_VOID) ts_push(ts, ws->ret_type);
        } else {
            /* stack-style: pop params */
            for (int i = ws->nparams - 1; i >= 0; i--) {
                if (ts->len > 0) ts_pop(ts, line);
            }
            if (ws->ret_type != TY_VOID) ts_push(ts, ws->ret_type);
        }
        break;
    }

    case N_IF: {
        Type cond = ts_pop(ts, line);
        (void)cond;
        /* save and restore stack for branches (simplified: just check both) */
        check_nodes(nd->then_body, nd->nthen, local, ts, cur_word);
        if (nd->else_body) check_nodes(nd->else_body, nd->nelse, local, ts, cur_word);
        break;
    }

    case N_BEGIN_UNTIL:
        check_nodes(nd->loop_body, nd->nloop, local, ts, cur_word);
        if (ts->len > 0) ts_pop(ts, line); /* condition value */
        break;

    case N_DO_LOOP:
        /* lo and hi were pushed before 'do' */
        if (ts->len >= 2) { ts_pop(ts, line); ts_pop(ts, line); }
        check_nodes(nd->loop_body, nd->nloop, local, ts, cur_word);
        break;

    case N_RET:
        if (nd->ret_is_writeback) {
            /* compute result is on stack, write through reference param */
            if (ts->len > 0) ts_pop(ts, line);
        } else if (nd->ret_name) {
            Symbol *s = st_lookup(local, nd->ret_name);
            if (!s) sem_error(line, "undeclared '%s' in ret", nd->ret_name);
            /* push the return value type (for codegen to know what to put in rax) */
            ts_push(ts, s->type);
        }
        break;

    case N_EOF_MARKER: break;
    default: break;
    }
}

static void check_nodes(Node **nodes, int n, SymTable *local, TypeStack *ts, Symbol *cur_word) {
    for (int i = 0; i < n; i++)
        check_node(nodes[i], local, ts, cur_word);
}

/* ---------------------------------------------------------------- public entry */
void type_check(NodeList *nl, Arena *arena) {
    g_arena  = arena;
    g_global = st_new(arena, NULL);

    /* pass 1: signatures */
    collect_globals(nl);
    /* by-ref inference */
    infer_by_ref_in_nodes(nl->data, nl->len);

    /* pass 2: type check top-level */
    TypeStack ts = {0};
    check_nodes(nl->data, nl->len, g_global, &ts, NULL);
}

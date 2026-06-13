#ifndef SYMBOL_H
#define SYMBOL_H

#include "ast.h"

typedef enum { SK_VAR, SK_ARRAY, SK_WORD, SK_STR_LIT } SymKind;

typedef struct Symbol {
    char    *name;
    SymKind  kind;
    Type     type;
    Type     elem_type;
    int      array_size;
    int      is_global;
    int      by_ref;        /* 1 if this is a by-reference parameter */
    long     offset;        /* rbp-relative offset for locals/params; 0 for globals */
    char    *asm_label;     /* assembly label for globals and string literals */
    /* words */
    Param   *params;
    int      nparams;
    Type     ret_type;
    int      frame_size;    /* total local frame bytes */
    int      body_is_operator;
} Symbol;

typedef struct SymTable {
    Symbol         **syms;
    int              len;
    int              cap;
    struct SymTable *parent;   /* NULL for global scope */
} SymTable;

/* Type-check and annotate the node list in-place. */
void type_check(NodeList *nl, Arena *arena);

/* Global symbol table and arena (set during type_check, used by codegen) */
extern SymTable *g_global;
extern Arena    *g_arena;

#endif /* SYMBOL_H */

#ifndef AST_H
#define AST_H

#include "common.h"
#include "token.h"

/* ----------------------------------------------------------------- Node kinds */
typedef enum {
    N_PUSH_INT,
    N_PUSH_FLOAT,   /* deferred — codegen rejects */
    N_PUSH_CHAR,
    N_PUSH_STR,     /* string literal → char[] constant */
    N_PUSH_BOOL,
    N_BINOP,        /* + - * / % = < > */
    N_STACKOP,      /* dup drop swap */
    N_PRINT,        /* .  — print without newline; print_type filled in by type checker */
    N_PRINT_NL,     /* .. — print with newline */
    N_LOAD,         /* variable name → push value */
    N_STORE,        /* -> name */
    N_ADDROF,       /* @name (standalone in bracket arg list) */
    N_ARR_READ,     /* arr idx @ */
    N_ARR_WRITE,    /* value arr idx ! */
    N_GLOBAL_DECL,
    N_LOCAL_DECL,
    N_WORD_DEF,
    N_CALL,
    N_IF,
    N_BEGIN_UNTIL,
    N_DO_LOOP,
    N_INPUT,        /* inputi / inputc */
    N_RET,          /* ret name  OR  ret … @ (write-back) */
    N_EOF_MARKER
} NodeKind;

/* ----------------------------------------------------------------- Param */
typedef struct {
    char *name;
    Type  type;
    int   by_ref;   /* 1 if this param is always passed @, set by Pass 1 */
} Param;

/* ----------------------------------------------------------------- Arg */
typedef struct {
    /* An argument in a bracket-style call: the expression to evaluate,
       plus whether it was written @name (by reference). */
    struct Node *expr;  /* typically N_LOAD or N_PUSH_INT etc. */
    int          by_ref;
} Arg;

/* ----------------------------------------------------------------- Node */
typedef struct Node {
    NodeKind kind;
    int      line;

    /* literal values */
    long     ival;
    double   fval;
    char    *sval;   /* string content (without quotes, null-terminated) */
    Type     tval;   /* type keyword literal */

    /* N_BINOP / N_STACKOP / N_INPUT */
    TokenType op;

    /* N_LOAD / N_STORE / N_ADDROF / N_GLOBAL_DECL / N_LOCAL_DECL / N_WORD_DEF / N_CALL */
    char  *name;

    /* declarations */
    Type   decl_type;
    Type   decl_elem_type;
    int    decl_array_size;    /* 0 = not an array */
    int    decl_has_init;
    long   decl_init_ival;
    char  *decl_init_sval;

    /* N_WORD_DEF */
    Param *params;
    int    nparams;
    Type   ret_type;           /* TY_VOID for ~ */
    int    body_is_operator;   /* 1 for fold/map words */
    struct Node **body;
    int    nbody;

    /* N_CALL */
    Arg   *bracket_args;       /* NULL = stack-style call */
    int    nbracket_args;

    /* N_IF */
    struct Node **then_body;
    int           nthen;
    struct Node **else_body;
    int           nelse;

    /* N_BEGIN_UNTIL / N_DO_LOOP */
    struct Node **loop_body;
    int           nloop;
    long          do_start, do_end;   /* N_DO_LOOP bounds */

    /* N_RET */
    int   ret_is_writeback;   /* 1 for  ret … @  form */
    char *ret_name;           /* name for  ret name  form */

    /* N_PRINT — filled in by type checker */
    Type print_type;

    /* N_CALL — fold word: static stack count filled in by type checker */
    int  fold_n;

} Node;

typedef struct {
    Node **data;
    int    len;
    int    cap;
} NodeList;

/* ----------------------------------------------------------------- parser */
#include "lexer.h"

NodeList parse(const TokenList *tl, Arena *arena);
void     dump_ast(const NodeList *nl, int indent);

#endif /* AST_H */

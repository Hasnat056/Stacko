#ifndef TOKEN_H
#define TOKEN_H

#include "common.h"

typedef enum {
    /* literals */
    T_INT_LIT,      /* 42, -7 */
    T_FLOAT_LIT,    /* 3.14  (deferred) */
    T_CHAR_LIT,     /* 'A'   */
    T_STR_LIT,      /* "hello" */
    T_BOOL_LIT,     /* true / false */
    /* names */
    T_IDENT,
    /* keywords */
    T_VAR,
    T_IF, T_ELSE, T_THEN,
    T_BEGIN, T_UNTIL,
    T_DO, T_LOOP,
    T_RET,
    T_INPUTI, T_INPUTC,
    /* types */
    T_TYPE,         /* int bool char float */
    /* operators */
    T_PLUS, T_MINUS, T_STAR, T_SLASH, T_PERCENT,
    T_EQ,           /* = (equality and test) */
    T_LT, T_GT,
    T_DUP, T_DROP, T_SWAP,
    T_DOT,          /* .  (print without newline) */
    T_DOT2,         /* .. (print with newline) */
    T_AT,           /* @ (array read when standalone) */
    T_BANG,         /* ! (array write) */
    /* punctuation */
    T_COLON,        /* : (word def start) */
    T_SEMI,         /* ; (word def end) */
    T_ARROW,        /* -> (store) */
    T_TILDE,        /* ~ (void return) */
    T_LPAREN, T_RPAREN,
    T_LBRACKET, T_RBRACKET,
    T_COMMA,
    T_ADDROF,       /* @ident — pass by reference (lexed as one token) */
    /* end-of-program marker */
    T_EOF_MARKER,   /* $$ */
    T_EOF
} TokenType;

typedef struct {
    TokenType type;
    char     *lexeme;   /* raw text (owned by arena) */
    long      ival;     /* for T_INT_LIT, T_CHAR_LIT, T_BOOL_LIT */
    double    fval;     /* for T_FLOAT_LIT */
    char     *sval;     /* for T_STR_LIT: content without quotes */
    Type      tval;     /* for T_TYPE: which type keyword */
    int       line, col;
} Token;

/* pretty-print for debugging */
const char *token_type_name(TokenType t);

typedef struct {
    Token  *data;
    int     len;
    int     cap;
} TokenList;

#endif /* TOKEN_H */

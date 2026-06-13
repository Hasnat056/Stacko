#ifndef COMMON_H
#define COMMON_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ types */
typedef enum {
    TY_INT,
    TY_BOOL,
    TY_CHAR,
    TY_CHAR_ARR,
    TY_INT_ARR,
    TY_BOOL_ARR,
    TY_FLOAT,       /* lexed/parsed but codegen rejects */
    TY_VOID,        /* ~ */
    TY_UNKNOWN
} Type;

static inline const char *type_name(Type t) {
    switch (t) {
        case TY_INT:      return "int";
        case TY_BOOL:     return "bool";
        case TY_CHAR:     return "char";
        case TY_CHAR_ARR: return "char[]";
        case TY_INT_ARR:  return "int[]";
        case TY_BOOL_ARR: return "bool[]";
        case TY_FLOAT:    return "float";
        case TY_VOID:     return "void";
        default:          return "?";
    }
}

/* element type for an array type */
static inline Type elem_type(Type t) {
    switch (t) {
        case TY_INT_ARR:  return TY_INT;
        case TY_BOOL_ARR: return TY_BOOL;
        case TY_CHAR_ARR: return TY_CHAR;
        default:          return TY_UNKNOWN;
    }
}

/* element size in bytes */
static inline int elem_size(Type t) {
    return (t == TY_CHAR) ? 1 : 8;
}

/* --------------------------------------------------------- error helpers */
void die(const char *msg);
void error_at(const char *file, int line, const char *fmt, ...);

/* ----------------------------------------------------------------- arena */
/* simple bump allocator so we never call free individually */
typedef struct Arena { char *buf; size_t cap; size_t used; } Arena;
Arena *arena_new(size_t cap);
void  *arena_alloc(Arena *a, size_t sz);
char  *arena_strdup(Arena *a, const char *s);

/* ------------------------------------------------------- dynamic arrays */
/* Usage: DA_PUSH(arr, len, cap, elem, type) */
#define DA_PUSH(arr, len, cap, elem, T)               \
    do {                                              \
        if ((len) >= (cap)) {                         \
            (cap) = (cap) ? (cap) * 2 : 8;           \
            (arr) = realloc((arr), (cap) * sizeof(T));\
            if (!(arr)) die("out of memory");         \
        }                                             \
        (arr)[(len)++] = (elem);                      \
    } while(0)

#endif /* COMMON_H */

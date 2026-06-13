#include "common.h"
#include <stdarg.h>
#include <stddef.h>

void die(const char *msg) {
    fprintf(stderr, "fatal: %s\n", msg);
    exit(1);
}

void error_at(const char *file, int line, const char *fmt, ...) {
    va_list ap;
    fprintf(stderr, "%s:%d: error: ", file, line);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
    exit(1);
}

Arena *arena_new(size_t cap) {
    Arena *a = malloc(sizeof(Arena));
    if (!a) die("out of memory");
    a->buf  = malloc(cap);
    if (!a->buf) die("out of memory");
    a->cap  = cap;
    a->used = 0;
    return a;
}

void *arena_alloc(Arena *a, size_t sz) {
    sz = (sz + 7) & ~(size_t)7;   /* 8-byte align */
    if (a->used + sz > a->cap) {
        a->cap  = (a->used + sz) * 2;
        a->buf  = realloc(a->buf, a->cap);
        if (!a->buf) die("out of memory");
    }
    void *p = a->buf + a->used;
    a->used += sz;
    memset(p, 0, sz);
    return p;
}

char *arena_strdup(Arena *a, const char *s) {
    size_t n = strlen(s) + 1;
    char  *p = arena_alloc(a, n);
    memcpy(p, s, n);
    return p;
}

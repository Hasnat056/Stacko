#ifndef LEXER_H
#define LEXER_H

#include "token.h"

TokenList lex(const char *src, const char *filename, Arena *arena);
void      dump_tokens(const TokenList *tl);

#endif /* LEXER_H */

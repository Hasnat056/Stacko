#ifndef PARSER_H
#define PARSER_H

#include "ast.h"

NodeList parse(const TokenList *tl, Arena *arena);
void     dump_ast(const NodeList *nl, int indent);

#endif /* PARSER_H */

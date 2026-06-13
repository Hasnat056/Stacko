#ifndef CODEGEN_H
#define CODEGEN_H

#include "ast.h"
#include "symbol.h"

/* Emit NASM x86-64 assembly for the given typed node list to fp. */
void codegen(const NodeList *nl, FILE *fp, Arena *arena);

#endif /* CODEGEN_H */

#include "parser.h"
#include <stdarg.h>

/* ---------------------------------------------------------------- context */
typedef struct {
    const Token *tokens;
    int          pos;
    int          len;
    const char  *filename;
    Arena       *arena;
} PCtx;

static Token *cur(PCtx *p)  { return (Token*)&p->tokens[p->pos]; }
static Token *peek1(PCtx *p) {
    return (p->pos+1 < p->len) ? (Token*)&p->tokens[p->pos+1] : (Token*)&p->tokens[p->len-1];
}
static Token *advance_p(PCtx *p) { Token *t = cur(p); if (p->pos < p->len-1) p->pos++; return t; }

static void parse_error(PCtx *p, const char *fmt, ...) {
    va_list ap;
    Token *t = cur(p);
    fprintf(stderr, "%s:%d: error: ", p->filename, t->line);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
    exit(1);
}

static Token *expect(PCtx *p, TokenType type) {
    if (cur(p)->type != type)
        parse_error(p, "expected '%s', got '%s'",
                    token_type_name(type), token_type_name(cur(p)->type));
    return advance_p(p);
}

/* ---------------------------------------------------------------- Node alloc */
static Node *new_node(PCtx *p, NodeKind kind) {
    Node *n = arena_alloc(p->arena, sizeof(Node));
    n->kind = kind;
    n->line = cur(p)->line;
    return n;
}

/* ---------------------------------------------------------------- type keyword */
static Type parse_type(PCtx *p) {
    if (cur(p)->type != T_TYPE)
        parse_error(p, "expected type keyword, got '%s'", cur(p)->lexeme);
    Type t = cur(p)->tval;
    advance_p(p);
    return t;
}

/* forward declaration */
static Node *parse_stmt(PCtx *p, int inside_word);
static void parse_body(PCtx *p, Node ***out, int *nout, TokenType terminator, int inside_word);

/* ---------------------------------------------------------------- parse_body
   Parses statements until terminator token is seen (does NOT consume it).
*/
static void parse_body(PCtx *p, Node ***out, int *nout, TokenType terminator, int inside_word) {
    Node **body = NULL; int len = 0, cap = 0;
    while (cur(p)->type != terminator && cur(p)->type != T_EOF) {
        Node *n = parse_stmt(p, inside_word);
        if (n) { DA_PUSH(body, len, cap, n, Node*); }
    }
    *out  = body;
    *nout = len;
}

/* ---------------------------------------------------------------- parse call args (bracket style)
   Called after we've consumed the '(' of a bracket-style call.
   Parses comma-separated arguments, each being:
     @ident      → by_ref = 1, expr = N_LOAD(ident)
     expr        → by_ref = 0, expr = the statement
   Stops at ')'.
*/
static void parse_bracket_args(PCtx *p, Arg **out, int *nout) {
    Arg *args = NULL; int len = 0, cap = 0;
    while (cur(p)->type != T_RPAREN && cur(p)->type != T_EOF) {
        Arg a = {0};
        if (cur(p)->type == T_ADDROF) {
            /* @ident */
            a.by_ref = 1;
            Node *load = new_node(p, N_LOAD);
            load->name = arena_strdup(p->arena, cur(p)->lexeme);
            advance_p(p); /* ADDROF */
            a.expr = load;
        } else {
            a.by_ref = 0;
            a.expr = parse_stmt(p, 0);
        }
        DA_PUSH(args, len, cap, a, Arg);
        if (cur(p)->type == T_COMMA) advance_p(p);
    }
    expect(p, T_RPAREN);
    *out  = args;
    *nout = len;
}

/* ---------------------------------------------------------------- parse_word_def */
static Node *parse_word_def(PCtx *p) {
    advance_p(p); /* consume ':' */
    Node *n = new_node(p, N_WORD_DEF);

    if (cur(p)->type != T_IDENT)
        parse_error(p, "expected word name after ':'");
    n->name = arena_strdup(p->arena, cur(p)->lexeme);
    advance_p(p);

    /* parameter list */
    expect(p, T_LPAREN);
    Param *params = NULL; int np = 0, pc = 0;
    while (cur(p)->type != T_RPAREN && cur(p)->type != T_EOF) {
        Param pm = {0};
        /* every parameter must be  TYPE name */
        if (cur(p)->type == T_ADDROF)
            parse_error(p, "@ is not allowed in a word declaration; use it at the call site");
        if (cur(p)->type != T_TYPE)
            parse_error(p, "parameter '%s' missing type", cur(p)->lexeme);
        pm.type = parse_type(p);
        if (cur(p)->type != T_IDENT)
            parse_error(p, "expected parameter name after type");
        pm.name = arena_strdup(p->arena, cur(p)->lexeme);
        advance_p(p);
        DA_PUSH(params, np, pc, pm, Param);
        if (cur(p)->type == T_COMMA) advance_p(p);
    }
    expect(p, T_RPAREN);
    n->params  = params;
    n->nparams = np;

    /* return type: -> TYPE  or  ~  or  nothing (→ void) */
    if (cur(p)->type == T_ARROW) {
        advance_p(p);
        n->ret_type = parse_type(p);
    } else if (cur(p)->type == T_TILDE) {
        advance_p(p);
        n->ret_type = TY_VOID;
    } else {
        n->ret_type = TY_VOID;
    }

    /* body — collect nodes until ';' */
    /* detect fold/operator body: a single operator token followed immediately by ';'
       (or ret … @ pattern) */
    int saved_pos = p->pos;

    /* check for  ret OP @  write-back form OR single-op fold */
    int body_is_op = 0;
    if (cur(p)->type == T_SEMI) {
        /* empty body */
    } else if (cur(p)->type == T_RET) {
        /* ret … @  — parse as body; NOT a fold word */
        body_is_op = 0;
    } else {
        /* Check if the body is exactly ONE operator followed by ';'  → fold word */
        TokenType tt = cur(p)->type;
        if ((tt==T_PLUS||tt==T_MINUS||tt==T_STAR||tt==T_SLASH||tt==T_PERCENT||
             tt==T_EQ||tt==T_LT||tt==T_GT||tt==T_DOT||tt==T_DROP||tt==T_DUP||tt==T_SWAP) &&
            peek1(p)->type == T_SEMI)
        {
            body_is_op = 1;
        }
    }
    n->body_is_operator = body_is_op;
    (void)saved_pos;

    parse_body(p, &n->body, &n->nbody, T_SEMI, 1);
    expect(p, T_SEMI);
    return n;
}

/* ---------------------------------------------------------------- parse_global_decl */
static Node *parse_global_decl(PCtx *p) {
    advance_p(p); /* consume 'var' */
    Node *n = new_node(p, N_GLOBAL_DECL);

    if (cur(p)->type != T_IDENT)
        parse_error(p, "expected variable name after 'var'");
    n->name = arena_strdup(p->arena, cur(p)->lexeme);
    advance_p(p);

    expect(p, T_COLON);
    n->decl_type = parse_type(p);

    /* array? */
    if (cur(p)->type == T_LBRACKET) {
        advance_p(p);
        if (cur(p)->type != T_INT_LIT)
            parse_error(p, "array size must be an integer literal");
        n->decl_array_size = (int)cur(p)->ival;
        advance_p(p);
        expect(p, T_RBRACKET);
        /* upgrade type to array */
        switch (n->decl_type) {
            case TY_INT:  n->decl_elem_type = TY_INT;  n->decl_type = TY_INT_ARR;  break;
            case TY_BOOL: n->decl_elem_type = TY_BOOL; n->decl_type = TY_BOOL_ARR; break;
            case TY_CHAR: n->decl_elem_type = TY_CHAR; n->decl_type = TY_CHAR_ARR; break;
            default: parse_error(p, "unsupported array element type");
        }
    }

    /* optional initialiser  = literal */
    if (cur(p)->type == T_EQ) {
        advance_p(p);
        n->decl_has_init = 1;
        if (cur(p)->type == T_INT_LIT || cur(p)->type == T_BOOL_LIT || cur(p)->type == T_CHAR_LIT) {
            n->decl_init_ival = cur(p)->ival;
            advance_p(p);
        } else if (cur(p)->type == T_FLOAT_LIT) {
            n->decl_init_ival = (long)cur(p)->fval; /* stored for completeness; codegen rejects float */
            advance_p(p);
        } else if (cur(p)->type == T_STR_LIT) {
            n->decl_init_sval = cur(p)->sval;
            advance_p(p);
        } else {
            parse_error(p, "expected literal after '=' in variable declaration");
        }
    }
    return n;
}

/* ---------------------------------------------------------------- parse_local_decl
   Called when the current token is a T_TYPE keyword inside a word body.
   Syntax:  TYPE name  or  TYPE name[N]  or  TYPE name = lit
*/
static Node *parse_local_decl(PCtx *p) {
    Node *n = new_node(p, N_LOCAL_DECL);
    n->decl_type = parse_type(p);

    if (cur(p)->type != T_IDENT)
        parse_error(p, "expected local variable name after type");
    n->name = arena_strdup(p->arena, cur(p)->lexeme);
    advance_p(p);

    if (cur(p)->type == T_LBRACKET) {
        advance_p(p);
        if (cur(p)->type != T_INT_LIT)
            parse_error(p, "array size must be an integer literal");
        n->decl_array_size = (int)cur(p)->ival;
        advance_p(p);
        expect(p, T_RBRACKET);
        switch (n->decl_type) {
            case TY_INT:  n->decl_elem_type = TY_INT;  n->decl_type = TY_INT_ARR;  break;
            case TY_BOOL: n->decl_elem_type = TY_BOOL; n->decl_type = TY_BOOL_ARR; break;
            case TY_CHAR: n->decl_elem_type = TY_CHAR; n->decl_type = TY_CHAR_ARR; break;
            default: parse_error(p, "unsupported array element type");
        }
    } else if (cur(p)->type == T_EQ) {
        advance_p(p);
        n->decl_has_init = 1;
        if (cur(p)->type == T_INT_LIT || cur(p)->type == T_BOOL_LIT || cur(p)->type == T_CHAR_LIT) {
            n->decl_init_ival = cur(p)->ival;
            advance_p(p);
        } else if (cur(p)->type == T_STR_LIT) {
            n->decl_init_sval = cur(p)->sval;
            advance_p(p);
        } else {
            parse_error(p, "expected literal after '=' in local declaration");
        }
    }
    return n;
}

/* ---------------------------------------------------------------- parse_stmt */
static Node *parse_stmt(PCtx *p, int inside_word) {
    Token *t = cur(p);

    switch (t->type) {

    /* --- literals --- */
    case T_INT_LIT: {
        Node *n = new_node(p, N_PUSH_INT);
        n->ival = t->ival; advance_p(p); return n;
    }
    case T_FLOAT_LIT: {
        Node *n = new_node(p, N_PUSH_FLOAT);
        n->fval = t->fval; advance_p(p); return n;
    }
    case T_CHAR_LIT: {
        Node *n = new_node(p, N_PUSH_CHAR);
        n->ival = t->ival; advance_p(p); return n;
    }
    case T_STR_LIT: {
        Node *n = new_node(p, N_PUSH_STR);
        n->sval = t->sval; advance_p(p); return n;
    }
    case T_BOOL_LIT: {
        Node *n = new_node(p, N_PUSH_BOOL);
        n->ival = t->ival; advance_p(p); return n;
    }

    /* --- operators --- */
    case T_PLUS: case T_MINUS: case T_STAR: case T_SLASH: case T_PERCENT:
    case T_EQ:   case T_LT:    case T_GT: {
        Node *n = new_node(p, N_BINOP);
        n->op = t->type; advance_p(p); return n;
    }
    case T_DUP: case T_DROP: case T_SWAP: {
        Node *n = new_node(p, N_STACKOP);
        n->op = t->type; advance_p(p); return n;
    }

    /* --- print --- */
    case T_DOT: {
        Node *n = new_node(p, N_PRINT);
        advance_p(p); return n;
    }
    case T_DOT2: {
        Node *n = new_node(p, N_PRINT_NL);
        advance_p(p); return n;
    }

    /* --- array read standalone @ --- */
    case T_AT: {
        Node *n = new_node(p, N_ARR_READ);
        advance_p(p); return n;
    }

    /* --- array write ! --- */
    case T_BANG: {
        Node *n = new_node(p, N_ARR_WRITE);
        advance_p(p); return n;
    }

    /* --- store: -> name --- */
    case T_ARROW: {
        advance_p(p);
        Node *n = new_node(p, N_STORE);
        if (cur(p)->type != T_IDENT)
            parse_error(p, "expected variable name after '->'");
        n->name = arena_strdup(p->arena, cur(p)->lexeme);
        advance_p(p);
        return n;
    }

    /* --- input --- */
    case T_INPUTI: {
        Node *n = new_node(p, N_INPUT);
        n->op = T_INPUTI; advance_p(p); return n;
    }
    case T_INPUTC: {
        Node *n = new_node(p, N_INPUT);
        n->op = T_INPUTC; advance_p(p); return n;
    }

    /* --- var (global decl anywhere) --- */
    case T_VAR:
        return parse_global_decl(p);

    /* --- type keyword → local decl (inside word only) --- */
    case T_TYPE:
        if (!inside_word)
            parse_error(p, "local declaration outside a word");
        return parse_local_decl(p);

    /* --- word def --- */
    case T_COLON:
        return parse_word_def(p);

    /* --- if / else / then --- */
    case T_IF: {
        advance_p(p); /* consume 'if' */
        Node *n = new_node(p, N_IF);
        /* then-body: collect stmts until ELSE or THEN */
        Node **tb = NULL; int tl2 = 0, tc2 = 0;
        while (cur(p)->type != T_THEN && cur(p)->type != T_ELSE && cur(p)->type != T_EOF) {
            Node *s = parse_stmt(p, inside_word);
            if (s) { DA_PUSH(tb, tl2, tc2, s, Node*); }
        }
        n->then_body = tb; n->nthen = tl2;
        if (cur(p)->type == T_ELSE) {
            advance_p(p);
            Node **eb = NULL; int el2 = 0, ec2 = 0;
            while (cur(p)->type != T_THEN && cur(p)->type != T_EOF) {
                Node *s = parse_stmt(p, inside_word);
                if (s) { DA_PUSH(eb, el2, ec2, s, Node*); }
            }
            n->else_body = eb; n->nelse = el2;
        }
        expect(p, T_THEN);
        return n;
    }

    /* --- begin / until --- */
    case T_BEGIN: {
        advance_p(p);
        Node *n = new_node(p, N_BEGIN_UNTIL);
        parse_body(p, &n->loop_body, &n->nloop, T_UNTIL, inside_word);
        expect(p, T_UNTIL);
        return n;
    }

    /* --- do / loop --- */
    case T_DO: {
        /* Syntax: lo hi do body loop  — lo and hi were already pushed on stack as nodes,
           but in source they appear BEFORE 'do'. So 'do' just starts the counted loop.
           The loop variable 'i' is built-in. */
        advance_p(p);
        Node *n = new_node(p, N_DO_LOOP);
        parse_body(p, &n->loop_body, &n->nloop, T_LOOP, inside_word);
        expect(p, T_LOOP);
        return n;
    }

    /* --- ret --- */
    case T_RET: {
        advance_p(p);
        Node *n = new_node(p, N_RET);
        /* ret @  (write-back)  OR  ret name  (value return) */
        if (cur(p)->type == T_AT) {
            n->ret_is_writeback = 1;
            advance_p(p);
        } else if (cur(p)->type == T_IDENT) {
            n->ret_name = arena_strdup(p->arena, cur(p)->lexeme);
            advance_p(p);
        }
        /* ret with nothing is valid for void words */
        return n;
    }

    /* --- @ident used as stand-alone statement (address-of push) --- */
    case T_ADDROF: {
        Node *n = new_node(p, N_ADDROF);
        n->name = arena_strdup(p->arena, cur(p)->lexeme);
        advance_p(p);
        return n;
    }

    /* --- ident → variable load  OR  function call --- */
    case T_IDENT: {
        char *name = arena_strdup(p->arena, cur(p)->lexeme);
        advance_p(p);
        if (cur(p)->type == T_LPAREN) {
            /* function call */
            advance_p(p); /* consume '(' */
            Node *n = new_node(p, N_CALL);
            n->name = name;
            if (cur(p)->type == T_RPAREN) {
                /* empty brackets = stack-style call */
                advance_p(p);
                n->bracket_args  = NULL;
                n->nbracket_args = 0;
            } else {
                /* bracket-style args */
                parse_bracket_args(p, &n->bracket_args, &n->nbracket_args);
            }
            return n;
        } else {
            Node *n = new_node(p, N_LOAD);
            n->name = name;
            return n;
        }
    }

    case T_EOF_MARKER: {
        Node *n = new_node(p, N_EOF_MARKER);
        advance_p(p);
        return n;
    }

    default:
        parse_error(p, "unexpected token '%s'", cur(p)->lexeme);
        return NULL;
    }

    return NULL; /* unreachable */
}

/* ---------------------------------------------------------------- parse */
NodeList parse(const TokenList *tl, Arena *arena) {
    /* verify $$ is present */
    int found_marker = 0;
    for (int i = 0; i < tl->len; i++)
        if (tl->data[i].type == T_EOF_MARKER) { found_marker = 1; break; }
    if (!found_marker)
        error_at("?", 0, "unexpected end of file: program must end with $$");

    PCtx p = {0};
    p.tokens   = tl->data;
    p.pos      = 0;
    p.len      = tl->len;
    p.filename = "?";
    p.arena    = arena;

    NodeList nl = {0};
    while (cur(&p)->type != T_EOF && cur(&p)->type != T_EOF_MARKER) {
        Node *n = parse_stmt(&p, 0);
        if (n) { DA_PUSH(nl.data, nl.len, nl.cap, n, Node*); }
    }

    /* check for tokens after $$ */
    if (cur(&p)->type == T_EOF_MARKER) {
        advance_p(&p);
        if (cur(&p)->type != T_EOF)
            error_at("?", cur(&p)->line, "unreachable code after end-of-program marker $$");
    }

    return nl;
}

/* ---------------------------------------------------------------- dump_ast */
static void dump_nodes(Node **nodes, int n, int indent);

static void dump_node(Node *n, int indent) {
    for (int i = 0; i < indent; i++) printf("  ");
    switch (n->kind) {
        case N_PUSH_INT:   printf("PUSH_INT %ld\n", n->ival); break;
        case N_PUSH_FLOAT: printf("PUSH_FLOAT %g\n", n->fval); break;
        case N_PUSH_CHAR:  printf("PUSH_CHAR '%c'\n", (char)n->ival); break;
        case N_PUSH_STR:   printf("PUSH_STR \"%s\"\n", n->sval); break;
        case N_PUSH_BOOL:  printf("PUSH_BOOL %s\n", n->ival?"true":"false"); break;
        case N_BINOP:      printf("BINOP %s\n", token_type_name(n->op)); break;
        case N_STACKOP:    printf("STACKOP %s\n", token_type_name(n->op)); break;
        case N_PRINT:      printf("PRINT\n"); break;
        case N_PRINT_NL:   printf("PRINT_NL\n"); break;
        case N_LOAD:       printf("LOAD %s\n", n->name); break;
        case N_STORE:      printf("STORE -> %s\n", n->name); break;
        case N_ADDROF:     printf("ADDROF @%s\n", n->name); break;
        case N_ARR_READ:   printf("ARR_READ @\n"); break;
        case N_ARR_WRITE:  printf("ARR_WRITE !\n"); break;
        case N_INPUT:      printf("INPUT %s\n", n->op==T_INPUTI?"inputi":"inputc"); break;
        case N_RET:
            if (n->ret_is_writeback) printf("RET_WRITEBACK @\n");
            else printf("RET %s\n", n->ret_name ? n->ret_name : "(void)");
            break;
        case N_GLOBAL_DECL:
            printf("GLOBAL_DECL %s : %s", n->name, type_name(n->decl_type));
            if (n->decl_array_size) printf("[%d]", n->decl_array_size);
            if (n->decl_has_init)   printf(" = %ld", n->decl_init_ival);
            printf("\n"); break;
        case N_LOCAL_DECL:
            printf("LOCAL_DECL %s : %s", n->name, type_name(n->decl_type));
            if (n->decl_array_size) printf("[%d]", n->decl_array_size);
            if (n->decl_has_init)   printf(" = %ld", n->decl_init_ival);
            printf("\n"); break;
        case N_WORD_DEF:
            printf("WORD_DEF %s(", n->name);
            for (int i = 0; i < n->nparams; i++) {
                if (i) printf(", ");
                printf("%s %s%s", type_name(n->params[i].type), n->params[i].name,
                       n->params[i].by_ref ? " [ref]" : "");
            }
            printf(") -> %s%s\n", type_name(n->ret_type),
                   n->body_is_operator ? " [fold]" : "");
            dump_nodes(n->body, n->nbody, indent+1);
            break;
        case N_CALL:
            printf("CALL %s %s\n", n->name,
                   n->bracket_args ? "(bracket)" : "(stack)");
            if (n->bracket_args) {
                for (int i = 0; i < n->nbracket_args; i++) {
                    for (int j = 0; j < indent+1; j++) printf("  ");
                    printf("ARG%s: ", n->bracket_args[i].by_ref ? "[@]" : "");
                    dump_node(n->bracket_args[i].expr, 0);
                }
            }
            break;
        case N_IF:
            printf("IF\n");
            for (int i = 0; i < indent+1; i++) printf("  ");
            printf("THEN:\n"); dump_nodes(n->then_body, n->nthen, indent+2);
            if (n->else_body) {
                for (int i = 0; i < indent+1; i++) printf("  ");
                printf("ELSE:\n"); dump_nodes(n->else_body, n->nelse, indent+2);
            }
            break;
        case N_BEGIN_UNTIL:
            printf("BEGIN_UNTIL\n");
            dump_nodes(n->loop_body, n->nloop, indent+1);
            break;
        case N_DO_LOOP:
            printf("DO_LOOP\n");
            dump_nodes(n->loop_body, n->nloop, indent+1);
            break;
        case N_EOF_MARKER: printf("$$\n"); break;
        default: printf("NODE(%d)\n", n->kind); break;
    }
}

static void dump_nodes(Node **nodes, int n, int indent) {
    for (int i = 0; i < n; i++) dump_node(nodes[i], indent);
}

void dump_ast(const NodeList *nl, int indent) {
    dump_nodes(nl->data, nl->len, indent);
}

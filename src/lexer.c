#include "lexer.h"
#include <ctype.h>
#include <stdarg.h>

/* --------------------------------------------------------- context */
typedef struct {
    const char *src;
    const char *filename;
    int         pos;
    int         line;
    int         col;
    Arena      *arena;
    TokenList   tl;
} Ctx;

static char peek(Ctx *c)          { return c->src[c->pos]; }
static char peek2(Ctx *c)         { return c->src[c->pos] ? c->src[c->pos+1] : 0; }
static char advance(Ctx *c) {
    char ch = c->src[c->pos++];
    if (ch == '\n') { c->line++; c->col = 1; } else { c->col++; }
    return ch;
}

static void lex_error(Ctx *c, const char *fmt, ...) {
    va_list ap;
    fprintf(stderr, "%s:%d:%d: error: ", c->filename, c->line, c->col);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fprintf(stderr, "\n");
    exit(1);
}

static void push_tok(Ctx *c, Token t) {
    DA_PUSH(c->tl.data, c->tl.len, c->tl.cap, t, Token);
}

static Token make_tok(Ctx *c, TokenType type, const char *lexeme) {
    Token t = {0};
    t.type   = type;
    t.lexeme = arena_strdup(c->arena, lexeme);
    t.line   = c->line;
    t.col    = c->col;
    return t;
}

/* --------------------------------------------------- escape in char/string */
static char parse_escape(Ctx *c) {
    char e = advance(c);
    switch (e) {
        case 'n':  return '\n';
        case 't':  return '\t';
        case 'r':  return '\r';
        case '0':  return '\0';
        case '\\': return '\\';
        case '\'': return '\'';
        case '"':  return '"';
        default:
            lex_error(c, "unknown escape '\\%c'", e);
            return 0;
    }
}

/* ----------------------------------------------------------- scan_string
   Accumulates content of "..." into a growable buffer.
   Returns arena-allocated, null-terminated string (without the quotes).
*/
static char *scan_string(Ctx *c) {
    char  *buf  = NULL;
    int    len  = 0, cap = 0;
    while (peek(c) && peek(c) != '"') {
        char ch;
        if (peek(c) == '\\') { advance(c); ch = parse_escape(c); }
        else                 { ch = advance(c); }
        DA_PUSH(buf, len, cap, ch, char);
    }
    if (!peek(c)) lex_error(c, "unterminated string literal");
    advance(c); /* closing " */
    DA_PUSH(buf, len, cap, '\0', char);
    return arena_strdup(c->arena, buf);
    /* note: buf is not freed (would need a scratch arena), it's small */
}

/* ----------------------------------------------------------- main lex */
TokenList lex(const char *src, const char *filename, Arena *arena) {
    Ctx c = {0};
    c.src      = src;
    c.filename = filename;
    c.pos      = 0;
    c.line     = 1;
    c.col      = 1;
    c.arena    = arena;

    while (peek(&c)) {
        /* skip whitespace */
        if (isspace((unsigned char)peek(&c))) { advance(&c); continue; }

        int tline = c.line, tcol = c.col;

        /* ---- comment: '(' followed by space/newline/tab or empty '()' ----
           Rule: '(' followed by whitespace or ')' → comment block; else LPAREN.
        */
        if (peek(&c) == '(') {
            char nx = peek2(&c);
            if (nx == ' ' || nx == '\t' || nx == '\n' || nx == '\r') {
                /* skip until matching ')' */
                advance(&c); /* '(' */
                int depth = 1;
                while (peek(&c) && depth > 0) {
                    char ch = advance(&c);
                    if (ch == '(') depth++;
                    else if (ch == ')') depth--;
                }
                if (depth != 0) lex_error(&c, "unterminated comment");
                continue;
            }
            /* else: LPAREN token below */
        }

        /* ---- $$ end-of-program marker ---- */
        if (peek(&c) == '$' && peek2(&c) == '$') {
            advance(&c); advance(&c);
            Token t = make_tok(&c, T_EOF_MARKER, "$$");
            t.line = tline; t.col = tcol;
            push_tok(&c, t);
            /* Do NOT break — continue lexing so parser can detect tokens after $$. */
            continue;
        }

        /* ---- @ident: by-reference argument OR standalone array-read @ ---- */
        if (peek(&c) == '@') {
            advance(&c);
            if (isalpha((unsigned char)peek(&c)) || peek(&c) == '_') {
                /* @ident → ADDROF token carrying the identifier name */
                char buf[256]; int bi = 0;
                while (isalnum((unsigned char)peek(&c)) || peek(&c) == '_')
                    buf[bi++] = advance(&c);
                buf[bi] = '\0';
                Token t = make_tok(&c, T_ADDROF, buf);
                t.line = tline; t.col = tcol;
                push_tok(&c, t);
            } else {
                Token t = make_tok(&c, T_AT, "@");
                t.line = tline; t.col = tcol;
                push_tok(&c, t);
            }
            continue;
        }

        /* ---- -> arrow or minus or negative number ---- */
        if (peek(&c) == '-') {
            if (peek2(&c) == '>') {
                advance(&c); advance(&c);
                Token t = make_tok(&c, T_ARROW, "->");
                t.line = tline; t.col = tcol;
                push_tok(&c, t);
                continue;
            }
            if (isdigit((unsigned char)peek2(&c))) {
                advance(&c); /* consume '-' */
                char buf[64]; int bi = 0;
                buf[bi++] = '-';
                while (isdigit((unsigned char)peek(&c))) buf[bi++] = advance(&c);
                /* float? */
                if (peek(&c) == '.' && isdigit((unsigned char)peek2(&c))) {
                    buf[bi++] = advance(&c); /* '.' */
                    while (isdigit((unsigned char)peek(&c))) buf[bi++] = advance(&c);
                    buf[bi] = '\0';
                    Token t = make_tok(&c, T_FLOAT_LIT, buf);
                    t.fval = atof(buf); t.line = tline; t.col = tcol;
                    push_tok(&c, t);
                } else {
                    buf[bi] = '\0';
                    Token t = make_tok(&c, T_INT_LIT, buf);
                    t.ival = atol(buf); t.line = tline; t.col = tcol;
                    push_tok(&c, t);
                }
                continue;
            }
            advance(&c);
            Token t = make_tok(&c, T_MINUS, "-");
            t.line = tline; t.col = tcol;
            push_tok(&c, t);
            continue;
        }

        /* ---- number literal ---- */
        if (isdigit((unsigned char)peek(&c))) {
            char buf[64]; int bi = 0;
            while (isdigit((unsigned char)peek(&c))) buf[bi++] = advance(&c);
            if (peek(&c) == '.' && isdigit((unsigned char)peek2(&c))) {
                buf[bi++] = advance(&c);
                while (isdigit((unsigned char)peek(&c))) buf[bi++] = advance(&c);
                buf[bi] = '\0';
                Token t = make_tok(&c, T_FLOAT_LIT, buf);
                t.fval = atof(buf); t.line = tline; t.col = tcol;
                push_tok(&c, t);
            } else {
                buf[bi] = '\0';
                Token t = make_tok(&c, T_INT_LIT, buf);
                t.ival = atol(buf); t.line = tline; t.col = tcol;
                push_tok(&c, t);
            }
            continue;
        }

        /* ---- char literal 'A' ---- */
        if (peek(&c) == '\'') {
            advance(&c); /* opening ' */
            char ch;
            if (peek(&c) == '\\') { advance(&c); ch = parse_escape(&c); }
            else                  { ch = advance(&c); }
            if (peek(&c) != '\'') lex_error(&c, "unterminated char literal");
            advance(&c); /* closing ' */
            char buf[4] = {ch, 0};
            Token t = make_tok(&c, T_CHAR_LIT, buf);
            t.ival = (unsigned char)ch;
            t.line = tline; t.col = tcol;
            push_tok(&c, t);
            continue;
        }

        /* ---- string literal ---- */
        if (peek(&c) == '"') {
            advance(&c); /* opening " */
            char *s = scan_string(&c);
            Token t = make_tok(&c, T_STR_LIT, s);
            t.sval = s;
            t.line = tline; t.col = tcol;
            push_tok(&c, t);
            continue;
        }

        /* ---- identifier / keyword ---- */
        if (isalpha((unsigned char)peek(&c)) || peek(&c) == '_') {
            char buf[256]; int bi = 0;
            while (isalnum((unsigned char)peek(&c)) || peek(&c) == '_')
                buf[bi++] = advance(&c);
            buf[bi] = '\0';

            Token t = {0};
            t.line = tline; t.col = tcol;
            t.lexeme = arena_strdup(c.arena, buf);

            /* keywords */
            if      (strcmp(buf,"var")    == 0) t.type = T_VAR;
            else if (strcmp(buf,"if")     == 0) t.type = T_IF;
            else if (strcmp(buf,"else")   == 0) t.type = T_ELSE;
            else if (strcmp(buf,"then")   == 0) t.type = T_THEN;
            else if (strcmp(buf,"begin")  == 0) t.type = T_BEGIN;
            else if (strcmp(buf,"until")  == 0) t.type = T_UNTIL;
            else if (strcmp(buf,"do")     == 0) t.type = T_DO;
            else if (strcmp(buf,"loop")   == 0) t.type = T_LOOP;
            else if (strcmp(buf,"ret")    == 0) t.type = T_RET;
            else if (strcmp(buf,"inputi") == 0) t.type = T_INPUTI;
            else if (strcmp(buf,"inputc") == 0) t.type = T_INPUTC;
            else if (strcmp(buf,"dup")    == 0) t.type = T_DUP;
            else if (strcmp(buf,"drop")   == 0) t.type = T_DROP;
            else if (strcmp(buf,"swap")   == 0) t.type = T_SWAP;
            else if (strcmp(buf,"true")   == 0) { t.type = T_BOOL_LIT; t.ival = 1; }
            else if (strcmp(buf,"false")  == 0) { t.type = T_BOOL_LIT; t.ival = 0; }
            /* type keywords */
            else if (strcmp(buf,"int")   == 0) { t.type = T_TYPE; t.tval = TY_INT; }
            else if (strcmp(buf,"bool")  == 0) { t.type = T_TYPE; t.tval = TY_BOOL; }
            else if (strcmp(buf,"char")  == 0) { t.type = T_TYPE; t.tval = TY_CHAR; }
            else if (strcmp(buf,"float") == 0) { t.type = T_TYPE; t.tval = TY_FLOAT; }
            else                               { t.type = T_IDENT; }

            push_tok(&c, t);
            continue;
        }

        /* ---- single-character tokens ---- */
        char ch = advance(&c);
        Token t = {0}; t.line = tline; t.col = tcol;
        char lex2[3] = {ch, 0, 0};
        t.lexeme = arena_strdup(c.arena, lex2);

        switch (ch) {
            case '+': t.type = T_PLUS;     break;
            case '*': t.type = T_STAR;     break;
            case '/': t.type = T_SLASH;    break;
            case '%': t.type = T_PERCENT;  break;
            case '=': t.type = T_EQ;       break;
            case '<': t.type = T_LT;       break;
            case '>': t.type = T_GT;       break;
            case '.':
                if (peek(&c) == '.') {
                    advance(&c);
                    t.type   = T_DOT2;
                    t.lexeme = arena_strdup(c.arena, "..");
                } else {
                    t.type = T_DOT;
                }
                break;
            case '!': t.type = T_BANG;     break;
            case ':': t.type = T_COLON;    break;
            case ';': t.type = T_SEMI;     break;
            case '~': t.type = T_TILDE;    break;
            case '(': t.type = T_LPAREN;   break;
            case ')': t.type = T_RPAREN;   break;
            case '[': t.type = T_LBRACKET; break;
            case ']': t.type = T_RBRACKET; break;
            case ',': t.type = T_COMMA;    break;
            default:
                lex_error(&c, "unexpected character '%c'", ch);
        }
        push_tok(&c, t);
    }

    /* synthetic EOF */
    Token eof = {0};
    eof.type = T_EOF;
    eof.lexeme = arena_strdup(c.arena, "<EOF>");
    eof.line = c.line; eof.col = c.col;
    push_tok(&c, eof);

    return c.tl;
}

/* ---------------------------------------------------------- dump_tokens */
const char *token_type_name(TokenType t) {
    switch (t) {
        case T_INT_LIT:    return "INT_LIT";
        case T_FLOAT_LIT:  return "FLOAT_LIT";
        case T_CHAR_LIT:   return "CHAR_LIT";
        case T_STR_LIT:    return "STR_LIT";
        case T_BOOL_LIT:   return "BOOL_LIT";
        case T_IDENT:      return "IDENT";
        case T_VAR:        return "var";
        case T_IF:         return "if";
        case T_ELSE:       return "else";
        case T_THEN:       return "then";
        case T_BEGIN:      return "begin";
        case T_UNTIL:      return "until";
        case T_DO:         return "do";
        case T_LOOP:       return "loop";
        case T_RET:        return "ret";
        case T_INPUTI:     return "inputi";
        case T_INPUTC:     return "inputc";
        case T_TYPE:       return "TYPE";
        case T_PLUS:       return "+";
        case T_MINUS:      return "-";
        case T_STAR:       return "*";
        case T_SLASH:      return "/";
        case T_PERCENT:    return "%";
        case T_EQ:         return "=";
        case T_LT:         return "<";
        case T_GT:         return ">";
        case T_DUP:        return "dup";
        case T_DROP:       return "drop";
        case T_SWAP:       return "swap";
        case T_DOT:        return ".";
        case T_DOT2:       return "..";
        case T_AT:         return "@";
        case T_BANG:       return "!";
        case T_COLON:      return ":";
        case T_SEMI:       return ";";
        case T_ARROW:      return "->";
        case T_TILDE:      return "~";
        case T_LPAREN:     return "(";
        case T_RPAREN:     return ")";
        case T_LBRACKET:   return "[";
        case T_RBRACKET:   return "]";
        case T_COMMA:      return ",";
        case T_ADDROF:     return "ADDROF";
        case T_EOF_MARKER: return "$$";
        case T_EOF:        return "EOF";
        default:           return "?";
    }
}

void dump_tokens(const TokenList *tl) {
    for (int i = 0; i < tl->len; i++) {
        Token *t = &tl->data[i];
        printf("%4d:%-3d  %-14s  %s\n",
               t->line, t->col,
               token_type_name(t->type),
               t->lexeme ? t->lexeme : "");
    }
}

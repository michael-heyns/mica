/* lexer.c */
#include "lexer.h"

#include <string.h>

/* ---- character classes (locale independent) ------------------------- */

static int is_digit(char c)     { return c >= '0' && c <= '9'; }
static int is_hex_digit(char c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static int is_ident_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static int is_ident_part(char c)  { return is_ident_start(c) || is_digit(c); }

/* ---- cursor helpers -------------------------------------------------- */

static char peek0(const Lexer* lx) { return *lx->cursor; }
static char peek1(const Lexer* lx) { return lx->cursor[0] != '\0' ? lx->cursor[1] : '\0'; }

static void advance(Lexer* lx)
{
    char c = *lx->cursor;
    if (c == '\0')
    {
        return;
    }
    lx->cursor++;
    if (c == '\n')
    {
        lx->line++;
        lx->column = 1;
    }
    else
    {
        lx->column++;
    }
}

static Token make_token(TokenKind kind, const char* start, const char* end,
                        int line, int column, const char* error)
{
    Token t;
    t.kind   = kind;
    t.start  = start;
    t.length = (size_t)(end - start);
    t.line   = line;
    t.column = column;
    t.error  = error;
    return t;
}

void lexer_init(Lexer* lx, const char* source, const char* filename)
{
    lx->source   = source;
    lx->cursor   = source;
    lx->filename = filename;
    lx->line     = 1;
    lx->column   = 1;

    /* skip a UTF-8 byte order mark if present */
    if ((unsigned char)source[0] == 0xEF && (unsigned char)source[1] == 0xBB &&
        (unsigned char)source[2] == 0xBF)
    {
        lx->cursor += 3;
    }
}

/* ---- whitespace and comments ----------------------------------------- */

/* Skips whitespace and comments. Returns NULL, or a message if a block
   comment was never closed (the position of its start is returned through
   the out parameters so the error token points at the right place). */
static const char* skip_trivia(Lexer* lx, const char** err_start, int* err_line, int* err_col)
{
    for (;;)
    {
        char c = peek0(lx);

        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v')
        {
            advance(lx);
        }
        else if (c == '/' && peek1(lx) == '/')
        {
            while (peek0(lx) != '\0' && peek0(lx) != '\n')
            {
                advance(lx);
            }
        }
        else if (c == '/' && peek1(lx) == '*')
        {
            *err_start = lx->cursor;
            *err_line  = lx->line;
            *err_col   = lx->column;
            advance(lx);
            advance(lx);
            while (!(peek0(lx) == '*' && peek1(lx) == '/'))
            {
                if (peek0(lx) == '\0')
                {
                    return "unterminated block comment";
                }
                advance(lx);
            }
            advance(lx);
            advance(lx);
        }
        else
        {
            return NULL;
        }
    }
}

/* ---- numbers ---------------------------------------------------------- */

static Token lex_number(Lexer* lx)
{
    const char* start = lx->cursor;
    int line = lx->line;
    int col  = lx->column;
    TokenKind kind = TOK_INT_LITERAL;
    const char* error = NULL;

    if (peek0(lx) == '0' && (peek1(lx) == 'x' || peek1(lx) == 'X'))
    {
        advance(lx);
        advance(lx);
        if (!is_hex_digit(peek0(lx)))
        {
            error = "hexadecimal literal has no digits";
        }
        while (is_hex_digit(peek0(lx)))
        {
            advance(lx);
        }
    }
    else if (peek0(lx) == '0' && (peek1(lx) == 'b' || peek1(lx) == 'B'))
    {
        advance(lx);
        advance(lx);
        if (peek0(lx) != '0' && peek0(lx) != '1')
        {
            error = "binary literal has no digits";
        }
        while (peek0(lx) == '0' || peek0(lx) == '1')
        {
            advance(lx);
        }
        if (is_digit(peek0(lx)))
        {
            error = "invalid digit in binary literal";
        }
    }
    else
    {
        while (is_digit(peek0(lx)))
        {
            advance(lx);
        }
        if (peek0(lx) == '.' && is_digit(peek1(lx)))
        {
            kind = TOK_FLOAT_LITERAL;
            advance(lx);
            while (is_digit(peek0(lx)))
            {
                advance(lx);
            }
        }
        if (peek0(lx) == 'e' || peek0(lx) == 'E')
        {
            char n = peek1(lx);
            int has_sign = (n == '+' || n == '-');
            char d = has_sign ? lx->cursor[2] : n;   /* safe: n != NUL when has_sign */
            if (is_digit(d))
            {
                kind = TOK_FLOAT_LITERAL;
                advance(lx);
                if (has_sign)
                {
                    advance(lx);
                }
                while (is_digit(peek0(lx)))
                {
                    advance(lx);
                }
            }
            else
            {
                error = "malformed exponent in number";
            }
        }
    }

    /* "12abc": a number must not run straight into letters */
    if (error == NULL && is_ident_part(peek0(lx)))
    {
        error = "invalid suffix on number";
    }
    if (error != NULL)
    {
        while (is_ident_part(peek0(lx)))
        {
            advance(lx);
        }
        return make_token(TOK_ERROR, start, lx->cursor, line, col, error);
    }
    return make_token(kind, start, lx->cursor, line, col, NULL);
}

/* ---- characters and strings ------------------------------------------ */

/* Called with the cursor on the backslash. Returns NULL or a message. */
static const char* scan_escape(Lexer* lx)
{
    char c;
    advance(lx);                       /* the backslash */
    c = peek0(lx);
    switch (c)
    {
    case 'n': case 'r': case 't': case '0': case '\\': case '\'': case '"':
        advance(lx);
        return NULL;
    case 'x':
        advance(lx);
        if (!is_hex_digit(peek0(lx)) || !is_hex_digit(peek1(lx)))
        {
            return "\\x escape needs two hexadecimal digits";
        }
        advance(lx);
        advance(lx);
        return NULL;
    default:
        if (c != '\0' && c != '\n')
        {
            advance(lx);
        }
        return "unknown escape sequence";
    }
}

static Token lex_quoted(Lexer* lx, char quote)
{
    const char* start = lx->cursor;
    int line = lx->line;
    int col  = lx->column;
    const char* error = NULL;
    int count = 0;

    advance(lx);                       /* opening quote */
    for (;;)
    {
        char c = peek0(lx);
        if (c == quote)
        {
            advance(lx);
            break;
        }
        if (c == '\0' || c == '\n')
        {
            error = (quote == '"') ? "unterminated string literal"
                                   : "unterminated character literal";
            break;
        }
        if (c == '\\')
        {
            const char* e = scan_escape(lx);
            if (e != NULL && error == NULL)
            {
                error = e;
            }
        }
        else
        {
            advance(lx);
        }
        count++;
    }

    if (error == NULL && quote == '\'')
    {
        if (count == 0)
        {
            error = "empty character literal";
        }
        else if (count > 1)
        {
            error = "character literal has more than one character";
        }
    }
    if (error != NULL)
    {
        return make_token(TOK_ERROR, start, lx->cursor, line, col, error);
    }
    return make_token(quote == '"' ? TOK_STRING_LITERAL : TOK_CHAR_LITERAL,
                      start, lx->cursor, line, col, NULL);
}

/* ---- identifiers, keywords, punctuators ------------------------------- */

typedef struct PunctEntry
{
    const char* text;
    size_t      length;
    TokenKind   kind;
} PunctEntry;

static const PunctEntry kPunct[] =
{
#define X(name, text) { text, sizeof(text) - 1, TOK_##name },
    MICA_PUNCTUATORS(X)
#undef X
};

static Token lex_word(Lexer* lx)
{
    const char* start = lx->cursor;
    int line = lx->line;
    int col  = lx->column;
    TokenKind kind;

    while (is_ident_part(peek0(lx)))
    {
        advance(lx);
    }
    kind = token_keyword_kind(start, (size_t)(lx->cursor - start));
    return make_token(kind, start, lx->cursor, line, col, NULL);
}

static Token lex_punctuator(Lexer* lx)
{
    const char* start = lx->cursor;
    int line = lx->line;
    int col  = lx->column;
    const PunctEntry* best = NULL;
    size_t i;

    for (i = 0; i < sizeof(kPunct) / sizeof(kPunct[0]); i++)
    {
        if (strncmp(start, kPunct[i].text, kPunct[i].length) == 0 &&
            (best == NULL || kPunct[i].length > best->length))
        {
            best = &kPunct[i];
        }
    }

    if (best == NULL)
    {
        advance(lx);
        return make_token(TOK_ERROR, start, lx->cursor, line, col, "unexpected character");
    }
    for (i = 0; i < best->length; i++)
    {
        advance(lx);
    }
    return make_token(best->kind, start, lx->cursor, line, col, NULL);
}

/* ---- public entry point ------------------------------------------------ */

Token lexer_next(Lexer* lx)
{
    const char* c_start = NULL;
    int c_line = 0;
    int c_col  = 0;
    const char* trivia_error = skip_trivia(lx, &c_start, &c_line, &c_col);
    char c;

    if (trivia_error != NULL)
    {
        return make_token(TOK_ERROR, c_start, lx->cursor, c_line, c_col, trivia_error);
    }

    c = peek0(lx);
    if (c == '\0')
    {
        return make_token(TOK_EOF, lx->cursor, lx->cursor, lx->line, lx->column, NULL);
    }
    if (is_digit(c))
    {
        return lex_number(lx);
    }
    if (is_ident_start(c))
    {
        return lex_word(lx);
    }
    if (c == '"' || c == '\'')
    {
        return lex_quoted(lx, c);
    }
    return lex_punctuator(lx);
}

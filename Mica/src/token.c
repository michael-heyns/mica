/* token.c */
#include "token.h"

#include <string.h>

static const char* const kKindNames[TOK_COUNT] =
{
    "EOF", "ERROR", "IDENT", "INT_LITERAL", "FLOAT_LITERAL",
    "CHAR_LITERAL", "STRING_LITERAL",
#define X(name, text) #name,
    MICA_KEYWORDS(X)
    MICA_PUNCTUATORS(X)
#undef X
};

typedef struct KeywordEntry
{
    const char* text;
    TokenKind   kind;
} KeywordEntry;

static const KeywordEntry kKeywords[] =
{
#define X(name, text) { text, TOK_##name },
    MICA_KEYWORDS(X)
#undef X
};

const char* token_kind_name(TokenKind kind)
{
    if ((int)kind < 0 || kind >= TOK_COUNT)
    {
        return "?";
    }
    return kKindNames[kind];
}

static const char* const kKindText[TOK_COUNT] =
{
    NULL, NULL, NULL, NULL, NULL, NULL, NULL,
#define X(name, text) text,
    MICA_KEYWORDS(X)
    MICA_PUNCTUATORS(X)
#undef X
};

const char* token_text(TokenKind kind)
{
    if ((int)kind < 0 || kind >= TOK_COUNT)
    {
        return NULL;
    }
    return kKindText[kind];
}

TokenKind token_keyword_kind(const char* text, size_t length)
{
    size_t i;
    for (i = 0; i < sizeof(kKeywords) / sizeof(kKeywords[0]); i++)
    {
        if (strlen(kKeywords[i].text) == length &&
            memcmp(kKeywords[i].text, text, length) == 0)
        {
            return kKeywords[i].kind;
        }
    }
    return TOK_IDENT;
}

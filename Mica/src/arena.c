/* arena.c */
#include "arena.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARENA_CHUNK_SIZE 65536u

void arena_init(Arena* a)
{
    a->head = NULL;
}

void arena_free(Arena* a)
{
    ArenaChunk* c = a->head;
    while (c != NULL)
    {
        ArenaChunk* next = c->next;
        free(c);
        c = next;
    }
    a->head = NULL;
}

void* arena_alloc(Arena* a, size_t size)
{
    void* p;

    size = (size + 15u) & ~(size_t)15u;
    if (size == 0)
    {
        size = 16;
    }

    if (a->head == NULL || a->head->used + size > a->head->size)
    {
        size_t       chunk_size = size > ARENA_CHUNK_SIZE ? size : ARENA_CHUNK_SIZE;
        ArenaChunk*  c = (ArenaChunk*)malloc(sizeof(ArenaChunk) + chunk_size);
        if (c == NULL)
        {
            fprintf(stderr, "mica: fatal: out of memory\n");
            exit(3);
        }
        c->next = a->head;
        c->used = 0;
        c->size = chunk_size;
        c->pad  = 0;
        a->head = c;
    }

    p = (char*)(a->head + 1) + a->head->used;
    a->head->used += size;
    memset(p, 0, size);
    return p;
}

char* arena_strndup(Arena* a, const char* s, size_t length)
{
    char* copy = (char*)arena_alloc(a, length + 1);
    memcpy(copy, s, length);
    copy[length] = '\0';
    return copy;
}

void ptrlist_push(Arena* a, PtrList* list, void* item)
{
    if (list->count == list->cap)
    {
        int    new_cap = list->cap == 0 ? 8 : list->cap * 2;
        void** items   = (void**)arena_alloc(a, (size_t)new_cap * sizeof(void*));
        if (list->count > 0)
        {
            memcpy(items, list->items, (size_t)list->count * sizeof(void*));
        }
        list->items = items;   /* the old buffer stays in the arena until it is freed */
        list->cap   = new_cap;
    }
    list->items[list->count++] = item;
}

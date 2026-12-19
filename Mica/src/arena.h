/* arena.h - bump allocator: everything is freed at once with arena_free().
   The AST and all its strings live in an arena, so there is no per-node
   cleanup and no leaks when the parser abandons a half-built construct. */
#ifndef MICA_ARENA_H
#define MICA_ARENA_H

#include <stddef.h>

typedef struct ArenaChunk
{
    struct ArenaChunk* next;
    size_t             used;
    size_t             size;
    size_t             pad;     /* keeps the data that follows 16-byte aligned */
} ArenaChunk;

typedef struct Arena
{
    ArenaChunk* head;
} Arena;

void  arena_init(Arena* a);
void  arena_free(Arena* a);

/* Zero-filled, 16-byte aligned. Exits the program if memory runs out. */
void* arena_alloc(Arena* a, size_t size);
char* arena_strndup(Arena* a, const char* s, size_t length);

/* Growable array of pointers whose storage lives in the arena. */
typedef struct PtrList
{
    void** items;
    int    count;
    int    cap;
} PtrList;

void ptrlist_push(Arena* a, PtrList* list, void* item);

#endif /* MICA_ARENA_H */

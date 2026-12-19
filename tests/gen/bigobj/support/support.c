#include <stdio.h>
#include <stdlib.h>

static int live = 0;
static int registered = 0;

static void report(void)
{
    printf("live heap blocks at exit: %d\n", live);
}

void* test_alloc(size_t size)
{
    if (!registered)
    {
        registered = 1;
        atexit(report);
    }
    live++;
    return malloc(size);
}

void test_free(void* ptr)
{
    if (ptr != NULL)
    {
        live--;
    }
    free(ptr);
}

int test_live(void)
{
    return live;
}

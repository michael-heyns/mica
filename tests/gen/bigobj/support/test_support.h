/* Forced into every generated .c by run-tests.ps1 (cl /FI): counts heap blocks to find leaks. */
#include <stddef.h>
void* test_alloc(size_t size);
void  test_free(void* ptr);
int   test_live(void);

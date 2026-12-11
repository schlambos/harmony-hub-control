/* Minimal C++ allocation shim for NimBLE's one C++ NPL file
 * (porting/npl/linux/src/os_eventq.cc, std::list based). Providing
 * operator new/delete keeps libc++ out of the static MIPS binary:
 * the list only ever holds event pointers, so malloc/free are enough. */
#include <stddef.h>
#include <stdlib.h>

void *operator new(size_t size) {
    void *p = malloc(size ? size : 1);
    if (!p) abort();
    return p;
}

void *operator new[](size_t size) {
    void *p = malloc(size ? size : 1);
    if (!p) abort();
    return p;
}

void operator delete(void *p) noexcept { free(p); }
void operator delete[](void *p) noexcept { free(p); }
void operator delete(void *p, size_t) noexcept { free(p); }
void operator delete[](void *p, size_t) noexcept { free(p); }

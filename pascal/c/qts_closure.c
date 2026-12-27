/*
 * quickts static linking: symbols the Free Pascal RTL / host units supply,
 * defined only for build-objs.bat's closure check (never linked into a program).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

int _fltused = 0x9875;

bool lre_check_stack_overflow(void *opaque, size_t alloca_size)
{
    (void)opaque;
    (void)alloca_size;
    return false;
}

int lre_check_timeout(void *opaque)
{
    (void)opaque;
    return 0;
}

void *lre_realloc(void *opaque, void *ptr, size_t size)
{
    (void)opaque;
    (void)ptr;
    (void)size;
    return NULL;
}

const uint64_t *lre_hash_key(void *opaque)
{
    (void)opaque;
    return NULL;
}

/* The memory of the engine on top of malloc, instead of TLSF. See heap.h. */
#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include "heap.h"

/* What malloc needs for each block. */
#define BLOCK_OVERHEAD 8

static int heap_over(const JSHeap *h, size_t base, size_t request)
{
    return base > h->limit || request > h->limit - base;
}

int heap_would_pass(JSHeap *h, size_t request)
{
    return heap_over(h, h->count, request);
}

size_t heap_usable_size(const void *ptr)
{
    return malloc_usable_size((void *)ptr);
}

JSHeap *heap_create(uint32_t vm, size_t rt_size)
{
    JSHeap *h = calloc(1, rt_size);
    if (!h)
        return NULL;
    heap_set_limit(h, (size_t)-1);
    h->rt_size = h->count = h->footprint = rt_size;
    h->vm = vm;
    return h;
}

/* The runtime is still read after this, so its owner frees it. */
void heap_destroy(JSHeap *h) { (void)h; }
void heap_set_remap(JSHeap *h, int on) { (void)h; (void)on; }

void *heap_alloc(JSHeap *h, size_t size)
{
    void *p;

    if (size == 0 || size > PTRDIFF_MAX || heap_over(h, h->count, size) || !(p = malloc(size)))
        return NULL;
    h->count += malloc_usable_size(p) + BLOCK_OVERHEAD;
    h->blocks++;
    return p;
}

void heap_free(JSHeap *h, void *ptr)
{
    if (!ptr)
        return;
    h->count -= malloc_usable_size(ptr) + BLOCK_OVERHEAD;
    h->blocks--;
    free(ptr);
}

void *heap_realloc(JSHeap *h, void *ptr, size_t size)
{
    size_t base;

    h->stopped = 0;
    if (!ptr)
        return heap_alloc(h, size);
    if (size == 0) {
        heap_free(h, ptr);
        return NULL;
    }
    base = h->count - malloc_usable_size(ptr);
    if (size > PTRDIFF_MAX || heap_over(h, base, size) || !(ptr = realloc(ptr, size)))
        return NULL;
    h->count = base + malloc_usable_size(ptr);
    return ptr;
}

void heap_release_start(JSHeap *h, size_t keep) { (void)h; (void)keep; }
JSMemRange heap_release_next_chunk(JSHeap *h) { return (JSMemRange){0, 0}; }
JSMemRange heap_release_next_range(JSHeap *h) { return (JSMemRange){0, 0}; }

/*
 * Copyright (c) 2026 The liustack/beastjs Authors.
 * SPDX-License-Identifier: MIT
 * Use of this source code is governed by the MIT license in LICENSE at the
 * root of this repository.
 */
#ifndef JS_HEAP_H
#define JS_HEAP_H

#include <stddef.h>
#include <stdint.h>

/* The memory of a VM: chunks the host maps for it, managed by TLSF (tlsf.c),
   counted and limited here. A block too big to share a chunk gets a chunk of
   its own, a dedicated chunk, which is not under TLSF: it goes back to the host
   as soon as its block is freed or moved (host_call, see host.h). quickjs.c sits on top (small blocks in arenas, the
   front cache). The state of a heap is the start of its JSRuntime, which lives
   in the first chunk, so there is no global. See docs/internals/allocator.md. */

/* The one thing the heap asks of its host: size bytes (a multiple of 64 KiB)
   of read and write memory for the VM vm, aligned to the page size and not
   necessarily zeroed, or 0 when the system has none. It never calls back into
   the engine. */
uintptr_t host_memory_grow(uint32_t vm, uintptr_t size);

/* A range of memory handed back to the host. */
typedef struct JSMemRange {
    uintptr_t addr;
    size_t len;
} JSMemRange;

/* The largest request the heap serves: TLSF's. */
#define JS_HEAP_MAX_REQUEST ((size_t)PTRDIFF_MAX - 8)

/* The largest request a new shared chunk of chunk bytes takes: a larger one
   gets a dedicated chunk. It is the test of heap_grow_block (need + need / 32
   + 64 at most half of the chunk past its header and the words of TLSF,
   HEAP_SHARED_OVERHEAD bytes) solved for need. A block that should stay in
   the shared chunks is sized with it (the segments of the register stack,
   engine/regvm.h). */
#define HEAP_SHARED_OVERHEAD 48
#define HEAP_SHARED_LINE(chunk) (((chunk) - HEAP_SHARED_OVERHEAD) / 2 - 64)
#define HEAP_SHARED_MAX(chunk)                       \
    (HEAP_SHARED_LINE(chunk) / 33 * 32 +             \
     (HEAP_SHARED_LINE(chunk) % 33 < 31 ? HEAP_SHARED_LINE(chunk) % 33 : 31))

typedef struct JSHeapChunk JSHeapChunk;

typedef struct JSHeap {
    void *tlsf;                /* the TLSF control, behind the runtime in the first chunk */
    JSHeapChunk *chunks;       /* the shared chunks, the first one first. It holds the runtime and cannot be released */
    JSHeapChunk *dedicated;    /* the dedicated chunks: one block each, outside TLSF */
    int remap;                 /* the host remaps a dedicated chunk (heap_set_remap) */
    size_t rt_size;            /* the runtime, which is part of count and not a block */
    size_t count;              /* the runtime and the blocks in use, and for each block its size and the 8 byte size word before it: MemorySize, what the limit and the GC count */
    /* The three words of the limit, in this order: the host writes held and
       limit (JS_GetHostLimit), and heap_limit_update says how. */
    size_t limit;              /* what count may reach: limit_set less held (0 when held reaches it), or (size_t)-1 for none */
    size_t limit_set;          /* the limit set (heap_set_limit), (size_t)-1 for none */
    size_t held;               /* bytes the host holds for the VM outside the heap, which a limit counts with count */
    size_t blocks;             /* blocks in use, the runtime not counted */
    size_t footprint;          /* the sum of the chunks, shared and dedicated */
    size_t footprint_limit;    /* 0 for none. Only stops growth, never takes memory back */
    size_t chunk_count;        /* shared and dedicated */
    size_t release_candidate;  /* bytes offered to the host so far */
    size_t release_target;     /* the release in progress */
    size_t release_offered;
    void *release_prev;
    const volatile int *stop;  /* the interrupt flag while the runtime lets a move stop (js_realloc_stop), read while a large block moves (heap_realloc), else NULL */
    int stopped;               /* the last heap_realloc failed because *stop was set */
    uint32_t vm;
} JSHeap;

/* limit from limit_set and held. With no limit set, held is not counted. */
static inline void heap_limit_update(JSHeap *h)
{
    if (h->limit_set == (size_t)-1)
        h->limit = (size_t)-1;
    else
        h->limit = h->limit_set > h->held ? h->limit_set - h->held : 0;
}

/* Set the limit of count with what the host holds, (size_t)-1 for none. */
static inline void heap_set_limit(JSHeap *h, size_t limit)
{
    h->limit_set = limit;
    heap_limit_update(h);
}

/* Start a heap for the VM vm: map the first chunk and put in it a zeroed
   block of rt_size bytes, which is the JSHeap and the rest of the runtime
   (the heap is its first field). Returns the heap, or NULL when the host
   gives no memory. Nothing is freed on failure: the host drops its chunks
   when it closes the VM. */
JSHeap *heap_create(uint32_t vm, size_t rt_size);

/* The end of the heap. The host takes the chunks back after this. */
void heap_destroy(JSHeap *h);

/* The host says, right after heap_create, that it can remap a dedicated chunk
   (host_call HOST_CALL_MEMORY_REMAP, see host.h). Then a dedicated block that
   outgrows its chunk gets a bigger chunk from the host in place of a new
   block and a copy, and the host refusing it is out of memory: the resize
   fails and nothing changes. Off by default, and then the engine never asks. */
void heap_set_remap(JSHeap *h, int on);

/* Like malloc, free and realloc, for a size of at least 1 and at most
   JS_HEAP_MAX_REQUEST. They fail (NULL) when count plus the size would pass
   limit (the limit set less held), when a new chunk is needed and the budget or the host refuses
   it, and for a size over the maximum. A failed heap_realloc leaves the block,
   its content and the count as they were. A block is 8 byte aligned. A block
   too big to share a chunk gets a dedicated chunk, and the chunk goes back to the
   host at once when the block is freed or moved by heap_realloc.

   A block that heap_realloc moves is copied HEAP_COPY_STEP bytes at a time,
   with a read of *stop (when stop is set) before each step, so that a block of
   a GiB does not hold up a stop for the time of its copy. When it is set, the
   new block is given back, the call fails as above, and stopped is set until
   the next heap_realloc: the caller tells a stop from running out of memory
   by it.

   When the size would pass limit and not limit_set, the heap first asks the
   host to give back what it holds for the VM (HOST_CALL_MEMORY_PRESSURE, see
   host.h), takes the result as held, updates limit, and checks again. */
#define HEAP_COPY_STEP ((size_t)1 << 20)
void *heap_alloc(JSHeap *h, size_t size);

/* Would count pass limit with request bytes more, once the host gave back
   what it holds for the VM as heap_alloc asks it? Nonzero when it would. For
   a caller that makes room another way when it would (a collection,
   js_trigger_gc_block in quickjs.c): what the host holds goes back first. */
int heap_would_pass(JSHeap *h, size_t request);
void heap_free(JSHeap *h, void *ptr);
void *heap_realloc(JSHeap *h, void *ptr, size_t size);

/* The size of the block, at least what was asked for. */
size_t heap_usable_size(const void *ptr);

/* Give memory back. heap_release_start(keep) plans to offer the free memory
   but keep bytes of it. Then heap_release_next_chunk returns whole free chunks
   (taken out of the heap, never the first) until its length is 0, and
   heap_release_next_range returns the inside of free blocks, which the host
   may drop the pages of, until its length is 0. The host does not touch the
   heap in between, and unmaps a chunk or drops the pages of a range as it
   likes. A range may be offered again by a later release. */
void heap_release_start(JSHeap *h, size_t keep);
JSMemRange heap_release_next_chunk(JSHeap *h);
JSMemRange heap_release_next_range(JSHeap *h);

/* Test builds (-DJS_HEAP_CHECK). heap_contains tells whether ptr lies in a
   chunk of the heap. heap_check walks the heap and returns 0 when TLSF is
   consistent and the counts, the blocks and the footprint are what the
   blocks and chunks add up to. Otherwise it returns a message. */
#ifdef JS_HEAP_CHECK
int heap_contains(const JSHeap *h, const void *ptr);
const char *heap_check(const JSHeap *h);
/* The size of the dedicated chunk that holds the block ptr, or 0 when the
   block is in a shared chunk. */
size_t heap_dedicated_size(const JSHeap *h, const void *ptr);
#endif

/* Test builds with AddressSanitizer (-DJS_HEAP_POISON): memory nobody may
   touch is poisoned, so that a use after free inside a chunk or an arena is
   found. */
#ifdef JS_HEAP_POISON
void __asan_poison_memory_region(void const volatile *addr, size_t size);
void __asan_unpoison_memory_region(void const volatile *addr, size_t size);
#define heap_poison(p, n) __asan_poison_memory_region((p), (n))
#define heap_unpoison(p, n) __asan_unpoison_memory_region((p), (n))
#else
#define heap_poison(p, n) ((void)0)
#define heap_unpoison(p, n) ((void)0)
#endif

#endif

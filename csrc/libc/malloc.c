/* malloc. The blocks are next to each other in the region of the instance, up to top. Free
 * blocks are in lists by size, and bitmaps show which lists are not empty, so that all
 * functions need a constant time. Two free blocks are never next to each other, and the last
 * block is never free: they are joined, or become part of the memory after top. The block
 * before top is therefore always in use. */
#include "../state.h"
#include <errno.h>
#include <malloc.h>
#include <string.h>

/* The header of a block, which is followed by its memory. */
typedef struct free_block
{
  /* The size of the block before this one. Its memory includes this field, so it is only
   * valid if that block is free. */
  uint64_t previous_size;
  /* The size with the header, a multiple of 16, and the flags. */
  uint64_t size;
  /* These are part of the memory of the block when it is in use. */
  struct free_block *next, *previous;
} __attribute__((aligned(16))) block;

#define USED 1
#define PREVIOUS_USED 2
#define FLAGS 15
#define HEADER 16
#define MIN_SIZE sizeof(block)
/* The end of the memory of a block that belongs to the header of the next one. */
#define SHARED sizeof(uint64_t)
#define MAX_REQUEST (UINTPTR_MAX > UINT32_MAX ? UINT64_C(1) << 32 : 1u << 31)
#define MIN_GROW (256 << 10)

#define SIZE(b) ((b)->size & ~(size_t)FLAGS)
#define AT(b, offset) ((block *)((uint8_t *)(b) + (offset)))
#define BLOCK(memory) AT(memory, -HEADER)
#define MEMORY(b) ((void *)((uint8_t *)(b) + HEADER))

/* The list for blocks of this size, which are not smaller than what the list stands for. */
static void find_bin(size_t size, int *row, int *column)
{
  int log = 63 - __builtin_clzll(size);
  *row = log - 5;
  *column = size >> (log - 4) & (MALLOC_COLUMNS - 1);
}

static void insert(malloc_state *m, block *b, size_t size)
{
  int row, column;
  find_bin(size, &row, &column);
  block *first = m->bins[row][column];
  b->previous = NULL;
  b->next = first;
  if (first)
    first->previous = b;
  m->bins[row][column] = b;
  m->rows |= 1u << row;
  m->columns[row] |= 1u << column;
}

static void unlink(malloc_state *m, block *b)
{
  if (b->next)
    b->next->previous = b->previous;
  if (b->previous)
  {
    b->previous->next = b->next;
    return;
  }

  int row, column;
  find_bin(SIZE(b), &row, &column);
  m->bins[row][column] = b->next;
  if (!b->next)
  {
    m->columns[row] &= ~(1u << column);
    if (!m->columns[row])
      m->rows &= ~(1u << row);
  }
}

/* Returns a free block that has at least this size, or NULL. */
static block *find(malloc_state *m, size_t size)
{
  int row, column;
  /* All blocks of the list must be large enough. */
  size_t step = (UINT64_C(1) << (63 - __builtin_clzll(size))) / MALLOC_COLUMNS;
  find_bin(size + step - 1, &row, &column);
  if (row >= MALLOC_ROWS)
    return NULL;

  uint32_t columns = m->columns[row] & (~0u << column);
  if (!columns)
  {
    uint32_t rows = m->rows & (uint32_t)(~UINT64_C(0) << (row + 1));
    if (!rows)
      return NULL;
    row = __builtin_ctz(rows);
    columns = m->columns[row];
  }
  return m->bins[row][__builtin_ctz(columns)];
}

/* Makes sure that the unused memory after top has this size. */
static bool reserve(malloc_state *m, size_t size)
{
  /* The header of the block that can follow. */
  size += HEADER;
  if (size <= (size_t)(m->end - m->top))
    return true;

  size_t missing = size - (m->end - m->top);
  size_t used = m->end - (uint8_t *)m;
  size_t more = missing > used / 8 ? missing : used / 8;
  if (more < MIN_GROW)
    more = MIN_GROW;
  for (;; more = missing)
  {
    more = (more + 0xffff) & ~(size_t)0xffff;
    if (host(HOST_GROW, address_of(m->end), more, 0, 0))
    {
      m->end += more;
      return true;
    }
    if (more <= ((missing + 0xffff) & ~(size_t)0xffff))
      return false;
  }
}

static void set_top(malloc_state *m, uint8_t *top)
{
  m->top = top;
  if (top > m->clean)
    m->clean = top;
}

/* Changes the size of a block in use and frees the rest. size is not larger than before. */
static void shrink(malloc_state *m, block *b, size_t size)
{
  size_t rest = SIZE(b) - size;
  if (rest < MIN_SIZE)
    return;
  b->size = size | (b->size & FLAGS);
  block *second = AT(b, size);
  second->size = rest | USED | PREVIOUS_USED;
  free(MEMORY(second));
}

static size_t block_size(size_t request)
{
  size_t size = (request + SHARED + 15) & ~(size_t)15;
  return size < MIN_SIZE ? MIN_SIZE : size;
}

void *malloc(size_t request)
{
  malloc_state *m = &STATE->heap;
  if (request >= MAX_REQUEST)
  {
    errno = ENOMEM;
    return NULL;
  }

  size_t size = block_size(request);
  block *b = find(m, size);
  if (b)
  {
    unlink(m, b);
    size_t found = SIZE(b);
    if (found - size >= MIN_SIZE)
    {
      block *rest = AT(b, size);
      rest->size = (found - size) | PREVIOUS_USED;
      AT(b, found)->previous_size = found - size;
      insert(m, rest, found - size);
      b->size = size | USED | (b->size & PREVIOUS_USED);
    }
    else
    {
      b->size |= USED;
      AT(b, found)->size |= PREVIOUS_USED;
    }
    return MEMORY(b);
  }

  if (!reserve(m, size))
  {
    errno = ENOMEM;
    return NULL;
  }
  b = (block *)m->top;
  b->size = size | USED | PREVIOUS_USED;
  set_top(m, m->top + size);
  return MEMORY(b);
}

void free(void *memory)
{
  if (!memory)
    return;

  malloc_state *m = &STATE->heap;
  block *b = BLOCK(memory);
  size_t size = SIZE(b);
  bool previous_used = b->size & PREVIOUS_USED;
  /* The block after b, before b can be joined with others. */
  block *next = AT(b, size);
  /* For is_allocated. */
  b->size = 0;

  if (!previous_used)
  {
    size_t before = b->previous_size;
    b = AT(b, -(ptrdiff_t)before);
    unlink(m, b);
    size += before;
  }

  /* The block before b is in use, because free blocks are always joined. */
  if ((uint8_t *)next != m->top && !(next->size & USED))
  {
    unlink(m, next);
    size += SIZE(next);
    next = AT(b, size);
  }
  if ((uint8_t *)next == m->top)
  {
    m->top = (uint8_t *)b;
    return;
  }

  b->size = size | PREVIOUS_USED;
  next->previous_size = size;
  next->size &= ~(size_t)PREVIOUS_USED;
  insert(m, b, size);
}

void *calloc(size_t count, size_t size)
{
  size_t total;
  if (__builtin_mul_overflow(count, size, &total))
  {
    errno = ENOMEM;
    return NULL;
  }

  uint8_t *clean = STATE->heap.clean;
  uint8_t *memory = malloc(total);
  if (memory && memory < clean + HEADER)
    memset(memory, 0, total);
  return memory;
}

void *realloc(void *memory, size_t request)
{
  if (!memory)
    return malloc(request);
  if (request >= MAX_REQUEST)
  {
    errno = ENOMEM;
    return NULL;
  }

  malloc_state *m = &STATE->heap;
  block *b = BLOCK(memory);
  size_t old = SIZE(b), size = block_size(request);

  if (size > old)
  {
    block *next = AT(b, old);
    if ((uint8_t *)next == m->top)
    {
      if (!reserve(m, size - old))
      {
        errno = ENOMEM;
        return NULL;
      }
      b->size += size - old;
      set_top(m, (uint8_t *)b + size);
      return memory;
    }

    size_t both = old + SIZE(next);
    if ((next->size & USED) || both < size)
    {
      void *result = malloc(request);
      if (result)
      {
        memcpy(result, memory, old - SHARED);
        free(memory);
      }
      return result;
    }

    unlink(m, next);
    b->size += SIZE(next);
    AT(b, both)->size |= PREVIOUS_USED;
  }

  shrink(m, b, size);
  return memory;
}

size_t malloc_usable_size(void *memory) { return memory ? SIZE(BLOCK(memory)) - SHARED : 0; }

/* Returns false if the address is not the one of a block in use. Go can pass addresses that were
 * already freed. */
bool malloc_is_used(void *memory)
{
  malloc_state *m = &STATE->heap;
  uint8_t *at = memory;
  if (at < (uint8_t *)(STATE + 1) + HEADER || at >= m->top || (uintptr_t)at & 15)
    return false;
  size_t size = SIZE(BLOCK(at));
  return (BLOCK(at)->size & (USED | 12)) == USED && size >= MIN_SIZE && size <= (size_t)(m->top - at) + HEADER;
}

/* Makes all memory that is not in use zero, except for the lists. */
void malloc_clear(void)
{
  malloc_state *m = &STATE->heap;
  for (int row = 0; row < MALLOC_ROWS; row++)
    for (int column = 0; column < MALLOC_COLUMNS; column++)
      for (block *b = m->bins[row][column]; b; b = b->next)
        memset(&b->previous + 1, 0, SIZE(b) - offsetof(block, previous) - sizeof(b->previous));
  /* The last block uses the first bytes after top. */
  memset(m->top + SHARED, 0, m->clean - m->top);
  m->clean = m->top;
}

/* Must be called before all other functions. Go sets the end. */
void malloc_init(void)
{
  malloc_state *m = &STATE->heap;
  m->top = (uint8_t *)(((uintptr_t)(STATE + 1) + 15) & ~(uintptr_t)15);
  m->clean = m->top;
}

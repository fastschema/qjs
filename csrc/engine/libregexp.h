/*
 * Regular Expression Engine
 *
 * Copyright (c) 2017-2018 Fabrice Bellard
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */
#ifndef LIBREGEXP_H
#define LIBREGEXP_H

#include <stddef.h>
#include <stdint.h>

#define LRE_FLAG_GLOBAL     (1 << 0)
#define LRE_FLAG_IGNORECASE (1 << 1)
#define LRE_FLAG_MULTILINE  (1 << 2)
#define LRE_FLAG_DOTALL     (1 << 3)
#define LRE_FLAG_UNICODE    (1 << 4)
#define LRE_FLAG_STICKY     (1 << 5)
#define LRE_FLAG_INDICES    (1 << 6) /* Unused by libregexp, just recorded. */
#define LRE_FLAG_NAMED_GROUPS (1 << 7) /* named groups are present in the regexp */
#define LRE_FLAG_UNICODE_SETS (1 << 8)

#define LRE_RET_MEMORY_ERROR (-1)
#define LRE_RET_TIMEOUT      (-2)

/* trailer length after the group name including the trailing '\0': the
   '\0', then the scope of the name (u32, see is_duplicate_group_name) */
#define LRE_GROUP_NAME_TRAILER_LEN 5

uint8_t *lre_compile(int *plen, char *error_msg, int error_msg_size,
                     const char *buf, size_t buf_len, int re_flags,
                     void *opaque);
int lre_get_alloc_count(const uint8_t *bc_buf);
int lre_get_capture_count(const uint8_t *bc_buf);
int lre_get_flags(const uint8_t *bc_buf);
const char *lre_get_groupnames(const uint8_t *bc_buf);
int lre_exec(uint8_t **capture,
             const uint8_t *bc_buf, const uint8_t *cbuf, int cindex, int clen,
             int cbuf_type, void *opaque);
/* lre_exec that never starts a match at clen, with cindex < clen */
int lre_exec_inside(uint8_t **capture,
                    const uint8_t *bc_buf, const uint8_t *cbuf, int cindex, int clen,
                    int cbuf_type, void *opaque);

/* lre_exec, or lre_exec_inside with LRE_POS_INSIDE, that gives the captures as
   positions: *ppos has the start and the end of each of the first n ones, in
   units, or -1 and -1 for one that did not take part. They stay until the next
   call for the same runtime. how is LRE_POS(cbuf_type, n), for a cbuf_type of 0
   or 1, with LRE_POS_INSIDE or not. */
#define LRE_POS(cbuf_type, n) ((cbuf_type) | (n) << 2)
#define LRE_POS_INSIDE 2
int lre_exec_pos(int32_t **ppos, const uint8_t *bc_buf, const uint8_t *cbuf,
                 int cindex, int clen, int how, void *opaque);

int lre_parse_escape(const uint8_t **pp, int allow_utf16);
/* lre_parse_escape that reads *flag (poll_flag) every LRE_SCAN_STEP digits of
   \u{...}, which leading zeros make as long as a script wants, and returns -3
   when it is set */
int lre_parse_escape_poll(const uint8_t **pp, int allow_utf16,
                          const volatile int *flag);

/* must be provided by the user: memory for lre_exec_pos, which stays until the
   next call, or NULL */
void *lre_capture_room(void *opaque, size_t size);
/* must be provided by the user: count one level of the nesting of the
   pattern, return non zero past the limit of the user, and then count
   nothing. Every 0 it returns has its lre_depth_leave. */
int lre_depth_enter(void *opaque);
void lre_depth_leave(void *opaque);
/* must be provided by the user, return non zero if time out */
int lre_check_timeout(void *opaque);
/* must be provided by the user: the word that is not 0 when the user asks
   to stop, which an execution reads at each of its steps */
const volatile int *lre_interrupt_flag(void *opaque);
void *lre_realloc(void *opaque, void *ptr, size_t size);
/* must be provided by the user: lre_realloc for the code of a compile,
   which grows by half each time. A block that moves may be copied in steps
   that read the interrupt flag, and NULL then means that the flag is set,
   or that there is no memory. */
void *lre_realloc_code(void *opaque, void *ptr, size_t size);

#ifdef QJS_JIT
/* must be provided by the user: where a runtime keeps the state of the machine
   code of its regexps (lre-jit-x64.h), NULL at first */
void **lre_jit_state(void *opaque);
/* must be provided by the user: takes (n is 1) or gives back (-1) a reference to
   the bytecode bc, which must not go away while there is machine code for it */
void lre_code_ref(void *opaque, const uint8_t *bc, int n);
/* frees the state */
void lre_jit_free(void *state, void *opaque, void (*free_memory)(void *, void *),
                  void (*free_code)(void *, const uint8_t *));
#endif

#endif /* LIBREGEXP_H */

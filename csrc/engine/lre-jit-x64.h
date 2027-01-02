/* qjs: regular expressions as machine code for amd64. libregexp.c includes this file.

   It compiles the bytecode of an expression that is used often, once for strings of 8-bit
   units and once for those of 16 bits. The result is what lre_exec_backtrack finds: the same
   match, captures and errors. An expression that it does not take stays in the interpreter.

   Positions are offsets in bytes from the end of the string: 0 is the end, all others are
   negative. So 32 bits are enough for a position, and the sign says whether a unit is left.

   The backtracking stack has entries of 8 bytes, a value and the place in the machine code that
   takes it: a position where another way goes on, or the old value of a capture. To fail is to
   jump to the place of the last entry. Under them, at the start of the same memory, are the
   captures, the registers of the loops, and two words for each lookahead.

   What makes it faster than a translation of each op:
   - The places where a match can start are searched with SSE: a character that all matches have
     at a known distance, or the set of the first characters.
   - first() finds the units that the code from an op on can start with. When the next unit
     decides between two ways, nothing is pushed.
   - A loop over one class is a scan. It has one entry on the stack for all its ways back, or
     none when what follows cannot start with a unit of the class.
   - pend says for each op whether an entry can be on the stack. When there is none, a failure
     goes to the next place to start, and captures need no entry with their old value. */

#include "../state.h"

typedef struct Jit {
    uint8_t *buf, *p, *end;
    void *rt;
} Jit;
#define JIT_AT(j, at) ((j)->buf + (at))
#define JIT_BUG(j) abort()
#define JIT_ASM_ONLY
#include "regvm-jit-x64.h"

/* ---- what a run has, and the state of a runtime ---- */

typedef struct LreRun {
    const uint8_t *end;       /* of the string */
    const volatile int *flag; /* of interrupts */
    int64_t start;            /* the position of the start of the string */
    uint8_t *limit;           /* above it the stack grows, at the start of a loop */
    int32_t *slots;           /* the captures, and then the rest of the memory */
    int32_t literal;          /* look for the literal of the plan before the first match */
    int32_t inside;           /* no match starts at the end of the string */
    const uint8_t *bc;
    int type;                 /* as REExecContext.cbuf_type */
    BOOL unicode;
    uint32_t slack;
    void *opaque;
    struct LreJit *lj;
    const uint8_t *entry;
    int64_t from;             /* JR_FROM while a helper runs */
    int cbuf_type;            /* as lre_exec has it */
} LreRun;

typedef struct LreCode {
    uint32_t entry;  /* from the start of the buffer, 0 when there is no code yet */
    uint32_t slack;  /* the most bytes that are pushed between two checks of the limit */
    uint32_t nslots;
    BOOL never;      /* the interpreter does it */
} LreCode;

typedef struct LreEntry {
    const uint8_t *bc; /* with a reference, see lre_code_ref */
    LreCode code[3];   /* by LreRun.type */
} LreEntry;

#define LRE_JIT_BYTES (4u << 20)
#define LRE_JIT_HEAT 256
#define LRE_JIT_READY 32
#define LRE_JIT_STACK 4096       /* the first size of the stack */
#define LRE_JIT_KEEP (64 << 10)  /* a bigger one is freed after the run */
#define LRE_JIT_OPS 2000         /* the most ops */
#define LRE_JIT_SLOTS 2000       /* the most captures and registers */
#define LRE_JIT_SLACK (32 << 10)
/* An expression is compiled after so many runs and one more for each two bytes of it, where a long
   string counts as several. */
#ifndef LRE_JIT_RUNS
#if defined(JIT_TICKS) && JIT_TICKS == 0
#define LRE_JIT_RUNS 0
#else
#define LRE_JIT_RUNS 12
#endif
#endif

typedef struct LreJit {
    uint8_t *buf, *p, *end;
    uint8_t *stack;
    size_t stack_size;
    LreEntry *table;
    uint32_t size, count; /* of table, a power of 2 */
    /* each ready for runs of its bc with strings of its cbuf_type, if bc is not NULL (lj_slot) */
    LreRun run[LRE_JIT_READY];
    BOOL has_folded[2];
    uint32_t folded[2][256]; /* lre_canonicalize of the units below 256 */
    struct { const uint8_t *bc; uint32_t heat; } heat[LRE_JIT_HEAT];
} LreJit;

/* ---- sets of units ---- */

enum { H_NONE, H_ALL, H_RANGES, H_CALL }; /* the units from 256 on */
#define LSET_RANGES 8

typedef struct LSet {
    uint64_t bits[4]; /* the units below 256 */
    uint8_t hi, n;
    uint8_t pairs;    /* in strings of type 2: it takes surrogates or characters from 0x10000 on */
    uint16_t r[2 * LSET_RANGES];
    const uint8_t *op;
} LSet;

/* the units that code can start with */
typedef struct LFirst {
    uint64_t bits[4];
    uint8_t hi;  /* some from 256 on */
    uint8_t end; /* it can go on at the end of the string */
    uint8_t any; /* nothing is known */
} LFirst;

#define BIT(b, c) ((b)[(c) >> 6] >> ((c) & 63) & 1)

static int lj_count(const uint64_t *b)
{
    return __builtin_popcountll(b[0]) + __builtin_popcountll(b[1]) +
        __builtin_popcountll(b[2]) + __builtin_popcountll(b[3]);
}

/* ---- the compiler ---- */

enum {
    LO_LABEL = 1,  /* something jumps here */
    LO_HEAD = 2,   /* something jumps back to here */
    LO_STAR = 4,   /* x* is this op and the two after it, x is one unit */
    LO_PLUS = 8,   /* x+ is this op and the one after it */
    LO_CHAIN = 16, /* alternatives, of which the next unit chooses */
    LO_PUSH = 32,  /* a loop or a split that can push */
    LO_REACH = 64,
    LO_PEND = 128,
};

typedef struct LOp {
    uint32_t pc;
    int32_t target; /* the index of the op, -1 none */
    uint8_t op, flags;
    uint16_t x; /* LO_CHAIN: the number of splits. A lookahead and its match: its slot. An op that
                   reads a character: its set. */
    int32_t mate; /* of a lookahead: its match. Of a match: its lookahead. */
} LOp;

typedef struct LFix { uint32_t site; int32_t label; BOOL rel; } LFix;
typedef struct LCold {
    int32_t at, yes, no, back; /* labels */
    LSet s;
    int kind;
} LCold;
enum { COLD_SET, COLD_WORD, COLD_PAIR, COLD_GROW };

#define LCHAIN_MAX 128
#define LCHAIN_WAYS 60

typedef struct LC {
    Jit j;
    LreJit *lj;
    void *opaque;
    const uint8_t *bc, *code;
    int type, unit;
    BOOL unicode, failed;
    LOp *ops;
    int nops, first_op;
    LSet *sets;    /* of the ops that read a character, see LOp.x */
    BOOL past_start; /* lj_first is for places that are not the start of the string */
    uint8_t *seen; /* for lj_first */
    int32_t *todo;
    int32_t *labels;
    int nlabel, clabel;
    LFix *fix;
    int nfix, cfix;
    LCold *cold;
    int ncold, ccold;
    uint8_t *data;
    int32_t *data_label; /* of each 16 bytes of data that start something, else 0 */
    int ndata, cdata;
    LSet *tabs;
    int ntab, ctab, tab_label;
    uint32_t slack;
    int captures, nreg, nslots;
    /* what is known at the op that is compiled */
    int adv;       /* bytes that JR_OFF is behind the position */
    int avail;     /* units that are left at least */
    int back;      /* units that are before the position at least */
    BOOL straight; /* there was no label since the start of the match */
    int upos;      /* when straight: how many units were read */
    uint32_t known;/* of these, the ones that the search has checked */
    uint64_t saved[LRE_JIT_SLOTS / 64 + 1]; /* when straight: the captures that are set */
} LC;

#define L_POP 0 /* fail, take the last entry */
#define L_ADV 1 /* fail, no entry is on the stack: try the next place */
#define L_NONE 2
#define L_TIMEOUT 3
#define L_UNDO 4 /* the code that restores slots, up to L_UNDO_END */
#define L_UNDO_END 5
#define L_MATCH 6
#define L_LEAVE 7
#define L_BASE 8 /* of the ops */
#define NEXT (-1)

#define JR_CODE RBX
#define JR_OFF RBP
#define JR_SP R12
#define JR_END R13
#define JR_SLOT R14
#define JR_RUN R15
/* lj_call saves these */
#define JR_FLAG R8
#define JR_START R9
#define JR_LIMIT R10
#define JR_FROM R11 /* where the match starts */

#define RUN(field) offsetof(LreRun, field)

static BOOL lj_room(LC *c, void *pp, int n, int *pcap, size_t size)
{
    void *p;
    int cap;
    if (n < *pcap)
        return TRUE;
    cap = *pcap ? *pcap * 2 : 64;
    p = lre_realloc(c->opaque, *(void **)pp, cap * size);
    if (!p) {
        c->failed = TRUE;
        return FALSE;
    }
    *(void **)pp = p;
    *pcap = cap;
    return TRUE;
}

static int lj_label(LC *c)
{
    if (!lj_room(c, &c->labels, c->nlabel, &c->clabel, sizeof(c->labels[0])))
        return L_NONE;
    c->labels[c->nlabel] = -1;
    return c->nlabel++;
}
static void lj_bind(LC *c, int l) { c->labels[l] = c->j.p - c->j.buf; }

static void lj_fix(LC *c, int label, BOOL rel)
{
    if (!lj_room(c, &c->fix, c->nfix, &c->cfix, sizeof(c->fix[0])))
        return;
    c->fix[c->nfix++] = (LFix){ c->j.p - c->j.buf - 4, label, rel };
}
static void lj_jmp(LC *c, int l)
{
    if (l == NEXT)
        return;
    e1(&c->j, 0xe9);
    e4(&c->j, 0);
    lj_fix(c, l, TRUE);
}
static void lj_jcc(LC *c, int cc, int l)
{
    e1(&c->j, 0x0f);
    e1(&c->j, 0x80 | cc);
    e4(&c->j, 0);
    lj_fix(c, l, TRUE);
}
/* yes when cc, else no. One of them can be NEXT. */
static void lj_either(LC *c, int cc, int yes, int no)
{
    if (yes == NEXT) {
        if (no != NEXT)
            lj_jcc(c, cc ^ 1, no);
        return;
    }
    lj_jcc(c, cc, yes);
    lj_jmp(c, no);
}

/* an instruction with the operand [code + index + label + add] */
static void lj_data(LC *c, int pfx, int w, int op, int reg, int index, int label, int add)
{
    e_rmx(&c->j, pfx, w, op, reg, JR_CODE, index, 0x10000000);
    memcpy(c->j.p - 4, &add, 4);
    lj_fix(c, label, FALSE);
}

/* n bytes, a multiple of 16, for the end of the code, at such an address. Returns their label. */
static int lj_bytes(LC *c, const void *p, int n)
{
    int i;
    for (i = 0; i + n <= c->ndata; i += 16) {
        if (c->data_label[i >> 4] && !memcmp(c->data + i, p, n))
            return c->data_label[i >> 4];
    }
    if (c->ndata + n > c->cdata) {
        int cap = 2 * c->cdata + n + 512;
        void *d = lre_realloc(c->opaque, c->data, cap), *l;
        if (d)
            c->data = d;
        l = lre_realloc(c->opaque, c->data_label, sizeof(int32_t) * (cap >> 4));
        if (l)
            c->data_label = l;
        if (!d || !l) {
            c->failed = TRUE;
            return L_NONE;
        }
        c->cdata = cap & ~15;
    }
    memset(c->data_label + (i = c->ndata >> 4), 0, sizeof(int32_t) * (n >> 4));
    memcpy(c->data + c->ndata, p, n);
    c->ndata += n;
    return c->data_label[i] = lj_label(c);
}
static int lj_bytes16(LC *c, int v)
{
    uint8_t b[16];
    int i;
    for (i = 0; i < 16; i++)
        b[i] = c->unit == 1 ? v : i & 1 ? v >> 8 : v;
    return lj_bytes(c, b, 16);
}

/* the bit of a table of 256 bytes that says whether a unit is in the set: 8 sets have one */
static int lj_table(LC *c, const uint64_t *bits)
{
    int i;
    for (i = 0; i < c->ntab; i++) {
        if (!memcmp(c->tabs[i].bits, bits, sizeof(c->tabs[i].bits)))
            return i;
    }
    if (!lj_room(c, &c->tabs, c->ntab, &c->ctab, sizeof(c->tabs[0])))
        return 0;
    memcpy(c->tabs[c->ntab].bits, bits, sizeof(c->tabs[0].bits));
    return c->ntab++;
}

static void lj_poll(LC *c)
{
    e_alumi(&c->j, 0, X_CMP, JR_FLAG, -1, 0, 0);
    lj_jcc(c, CC_NE, L_TIMEOUT);
}

/* calls C. rax has the result, and the registers of the run are as before. */
static void lj_call(LC *c, const void *fn)
{
    Jit *j = &c->j;
    e_store(j, 1, JR_FROM, JR_RUN, RUN(from));
    e_call(j, fn);
    e_load(j, 1, JR_FROM, JR_RUN, RUN(from));
    e_load(j, 1, JR_FLAG, JR_RUN, RUN(flag));
    e_load(j, 1, JR_START, JR_RUN, RUN(start));
    e_load(j, 1, JR_LIMIT, JR_RUN, RUN(limit));
}

/* ---- what machine code calls ---- */

/* whether the op at pc, which reads one character, takes c */
static BOOL lj_takes(const uint8_t *pc, uint32_t c, BOOL unicode)
{
    switch (pc[0]) {
    case REOP_char: return c == get_u16(pc + 1);
    case REOP_char_i: return lre_canonicalize(c, unicode) == get_u16(pc + 1);
    case REOP_char32: return c == get_u32(pc + 1);
    case REOP_char32_i: return lre_canonicalize(c, unicode) == get_u32(pc + 1);
    case REOP_dot: return !is_line_terminator(c);
    case REOP_any: return TRUE;
    case REOP_space: return lre_is_space(c) != 0;
    case REOP_not_space: return lre_is_space(c) == 0;
    case REOP_range: return lre_in_range(pc, c);
    case REOP_range_i: return lre_in_range(pc, lre_canonicalize(c, unicode));
    case REOP_range32: return lre_in_range32(pc, c);
    case REOP_range32_i: return lre_in_range32(pc, lre_canonicalize(c, unicode));
    default: abort();
    }
}
static uint64_t lj_takes_call(const uint8_t *pc, uint32_t c, int unicode)
{
    return lj_takes(pc, c, unicode) != 0;
}

/* the position after the character at off, when the op takes it, else 1 */
static int64_t lj_pair(LreRun *r, const uint8_t *pc, int64_t off)
{
    const uint8_t *p = r->end + off;
    uint32_t ch;
    GET_CHAR(ch, p, r->end, 2);
    return lj_takes(pc, ch, r->unicode) ? p - r->end : 1;
}

/* the position after a back reference, 1 when it does not match, 2 after an interrupt */
static int64_t lj_back_reference(LreRun *r, const uint8_t *pc, int64_t off)
{
    const uint8_t *start = r->end + r->start, *end = r->end, *cptr = end + off, *p, *p0, *p1;
    BOOL fold = pc[0] == REOP_back_reference_i || pc[0] == REOP_backward_back_reference_i;
    BOOL backward = pc[0] == REOP_backward_back_reference ||
        pc[0] == REOP_backward_back_reference_i;
    int i, k, n = get_u16(pc + 1), steps = 0, type = r->type;
    uint32_t c1, c2;

    for (i = 0; i < n; i++) {
        k = get_u16(pc + 3 + 2 * i);
        if (k >= lre_capture_count(r->bc))
            return 1;
        if (r->slots[2 * k] > 0 || r->slots[2 * k + 1] > 0)
            continue;
        p0 = end + r->slots[2 * k];
        p1 = end + r->slots[2 * k + 1];
        p = backward ? p1 : p0;
        while (backward ? p > p0 : p < p1) {
            if (++steps % 256 == 0 && poll_flag(r->flag))
                return 2;
            if (backward) {
                if (cptr == start)
                    return 1;
                GET_PREV_CHAR(c1, p, p0, type);
                GET_PREV_CHAR(c2, cptr, start, type);
            } else {
                if (cptr >= end)
                    return 1;
                GET_CHAR(c1, p, p1, type);
                GET_CHAR(c2, cptr, end, type);
            }
            if (fold) {
                c1 = lre_canonicalize(c1, r->unicode);
                c2 = lre_canonicalize(c2, r->unicode);
            }
            if (c1 != c2)
                return 1;
        }
        break;
    }
    return cptr - end;
}

/* the stack at sp is full: its new place, or 0 */
/* the stack moved, or the code is gone: all runs but r have to be made ready again */
static void lj_not_ready(LreJit *lj, LreRun *r)
{
    int i;
    for (i = 0; i < LRE_JIT_READY; i++) {
        if (&lj->run[i] != r)
            lj->run[i].bc = NULL;
    }
}

static uint8_t *lj_grow(LreRun *r, uint8_t *sp)
{
    LreJit *lj = r->lj;
    size_t used = sp - lj->stack, size = lj->stack_size + lj->stack_size / 2;
    uint8_t *p;
    if (size < used + 2 * (size_t)r->slack)
        size = used + 2 * (size_t)r->slack;
    if (size > UINT32_MAX)
        return NULL;
    p = lre_realloc(r->opaque, lj->stack, size);
    if (!p)
        return NULL;
    lj->stack = p;
    lj->stack_size = size;
    r->slots = (int32_t *)p;
    r->limit = p + size - r->slack;
    lj_not_ready(lj, r);
    return p + used;
}

/* where the first match can start at or after off, see lre_literal. 1 none, 2 interrupt. */
static int64_t lj_literal(LreRun *r, int64_t off)
{
    const uint8_t *plan = r->bc + RE_HEADER_LEN + get_u32(r->bc + RE_HEADER_BYTECODE_LEN);
    int shift = r->type != 0, n;
    r->literal = 0;
    n = lre_literal(plan, r->end + r->start, (off - r->start) >> shift, -r->start >> shift,
                    shift, r->opaque);
    if (n < 0)
        return n == LRE_RET_TIMEOUT ? 2 : 1;
    return r->start + ((int64_t)n << shift);
}

/* ---- sets ---- */

static BOOL lj_is_unit(int op)
{
    return ((LRE_READ_OPS | 1ULL << REOP_dot | 1ULL << REOP_any | 1ULL << REOP_space |
             1ULL << REOP_not_space) >> op) & 1;
}

static const uint32_t *lj_folded(LC *c)
{
    LreJit *lj = c->lj;
    int i;
    if (!lj->has_folded[c->unicode]) {
        for (i = 0; i < 256; i++)
            lj->folded[c->unicode][i] = lre_canonicalize(i, c->unicode);
        lj->has_folded[c->unicode] = TRUE;
    }
    return lj->folded[c->unicode];
}

/* adds the characters from low to high to the units from 256 on */
static void lj_high(LC *c, LSet *s, uint32_t low, uint32_t high)
{
    if (c->type == 2 && high >= 0xd800 && low <= 0xdfff)
        s->pairs = TRUE;
    if (high > 0xffff) {
        s->pairs = c->type == 2;
        high = 0xffff;
    }
    if (low < 256)
        low = 256;
    if (low > high || s->hi == H_CALL)
        return;
    if (s->n && s->r[2 * s->n - 1] + 1u >= low) {
        s->r[2 * s->n - 1] = high;
    } else if (s->n == LSET_RANGES) {
        s->hi = H_CALL;
        return;
    } else {
        s->r[2 * s->n] = low;
        s->r[2 * s->n++ + 1] = high;
    }
    s->hi = s->r[0] == 256 && s->r[1] == 0xffff ? H_ALL : H_RANGES;
}

static void lj_make_set(LC *c, const uint8_t *pc, LSet *s)
{
    static const uint16_t space[] = { 0x1680, 0x1680, 0x2000, 0x200a, 0x2028, 0x2029, 0x202f,
                                      0x202f, 0x205f, 0x205f, 0x3000, 0x3000, 0xfeff, 0xfeff };
    const uint32_t *folded;
    BOOL fold = pc[0] == REOP_char_i || pc[0] == REOP_char32_i || pc[0] == REOP_range_i ||
        pc[0] == REOP_range32_i;
    uint32_t i, n, lo, hi, v;

    memset(s, 0, sizeof(*s));
    s->op = pc;
    if (fold) {
        folded = lj_folded(c);
        for (i = 0; i < 256; i++) {
            v = folded[i];
            switch (pc[0]) {
            case REOP_char_i: n = v == get_u16(pc + 1); break;
            case REOP_char32_i: n = v == get_u32(pc + 1); break;
            case REOP_range_i: n = lre_in_range(pc, v); break;
            default: n = lre_in_range32(pc, v); break;
            }
            s->bits[i >> 6] |= (uint64_t)n << (i & 63);
        }
    } else {
        for (i = 0; i < 256; i++)
            s->bits[i >> 6] |= (uint64_t)(lj_takes(pc, i, c->unicode) != 0) << (i & 63);
    }
    if (c->type == 0)
        return;
    switch (pc[0]) {
    case REOP_char:
    case REOP_char_i:
    case REOP_char32:
    case REOP_char32_i:
        v = pc[0] == REOP_char || pc[0] == REOP_char_i ? get_u16(pc + 1) : get_u32(pc + 1);
        lj_high(c, s, v, v);
        /* Outside unicode mode, nothing from 128 on folds to a character below. In it, two
           characters do. */
        if (fold && (v >= 128 || (c->unicode && (lre_canonicalize(0x17f, TRUE) == v ||
                                                 lre_canonicalize(0x212a, TRUE) == v))))
            s->hi = H_CALL;
        break;
    case REOP_dot:
        lj_high(c, s, 0, 0x2027);
        lj_high(c, s, 0x202a, 0x10ffff);
        break;
    case REOP_any:
        lj_high(c, s, 0, 0x10ffff);
        break;
    case REOP_space:
        for (i = 0; i < countof(space); i += 2)
            lj_high(c, s, space[i], space[i + 1]);
        break;
    case REOP_not_space:
        for (i = 0, lo = 0; i < countof(space); i += 2) {
            lj_high(c, s, lo, space[i] - 1);
            lo = space[i + 1] + 1;
        }
        lj_high(c, s, lo, 0x10ffff);
        break;
    default:
        n = get_u16(pc + 1);
        for (i = 0; i < n; i++) {
            if (pc[0] == REOP_range || pc[0] == REOP_range_i) {
                lo = get_u16(pc + 3 + 4 * i);
                hi = get_u16(pc + 5 + 4 * i);
                if (i == n - 1 && hi == 0xffff)
                    hi = 0x10ffff;
            } else {
                lo = get_u32(pc + 3 + 8 * i);
                hi = get_u32(pc + 7 + 8 * i);
            }
            lj_high(c, s, lo, hi);
        }
        /* a character from 256 on can fold to one below, which the set does not have */
        if (fold && !(n == 1 && lo == 0 && s->hi == H_ALL))
            s->hi = H_CALL;
        break;
    }
}

/* the set of op i, which reads one character */
static const LSet *lj_set(LC *c, int i) { return &c->sets[c->ops[i].x]; }

/* a set of one unit, or of both cases of an ASCII letter: then *mask is 0x20. -1 for others. */
static int lj_single(const LSet *s, int *mask)
{
    int n = lj_count(s->bits), i, k;
    *mask = 0;
    if (n == 0 && s->hi == H_RANGES && s->n == 1 && s->r[0] == s->r[1])
        return s->r[0];
    if (s->hi != H_NONE || n < 1 || n > 2)
        return -1;
    for (i = 0; !BIT(s->bits, i); i++)
        ;
    if (n == 1)
        return i;
    k = i | 0x20;
    if (k == i || !BIT(s->bits, k))
        return -1;
    *mask = 0x20;
    return k;
}

static void lj_from_first(LSet *s, const LFirst *f)
{
    memset(s, 0, sizeof(*s));
    memcpy(s->bits, f->bits, sizeof(s->bits));
    s->hi = f->hi ? H_ALL : H_NONE;
}

/* what the code from op i on can start with, or more than that */
static void lj_first(LC *c, int i, LFirst *f)
{
    const LSet *s;
    int n = 0, k, budget = c->nops > 500 ? 60 : 300;

    memset(f, 0, sizeof(*f));
    memset(c->seen, 0, c->nops);
    c->todo[n++] = i;
    while (n > 0) {
        i = c->todo[--n];
        while (!c->seen[i]) {
            LOp *o = &c->ops[i];
            c->seen[i] = 1;
            if (--budget < 0)
                goto any;
            if (lj_is_unit(o->op)) {
                s = lj_set(c, i);
                for (k = 0; k < 4; k++)
                    f->bits[k] |= s->bits[k];
                f->hi |= s->hi != H_NONE || s->pairs;
                break;
            }
            switch (o->op) {
            case REOP_line_end_m:
                f->bits[0] |= 1 << '\n' | 1 << '\r';
                f->hi = c->type != 0;
                /* fall through */
            case REOP_line_end:
                f->end = TRUE;
                goto next;
            case REOP_split_goto_first:
            case REOP_split_next_first:
            case REOP_loop:
            case REOP_loop_split_goto_first:
            case REOP_loop_split_next_first:
            case REOP_loop_check_adv_split_goto_first:
            case REOP_loop_check_adv_split_next_first:
                c->todo[n++] = o->target;
                i++;
                break;
            case REOP_goto:
            case REOP_lookahead:
            case REOP_negative_lookahead:
                i = o->target;
                break;
            case REOP_save_start:
            case REOP_save_end:
            case REOP_save_reset:
            case REOP_set_i32:
            case REOP_set_char_pos:
            case REOP_check_advance:
            case REOP_line_start:
                if (c->past_start && o->op == REOP_line_start)
                    goto next;
                /* fall through */
            case REOP_line_start_m:
            case REOP_word_boundary:
            case REOP_word_boundary_i:
            case REOP_not_word_boundary:
            case REOP_not_word_boundary_i:
                i++;
                break;
            default:
                goto any;
            }
        }
    next:;
    }
    if (lj_count(f->bits) == 256 && f->hi && f->end)
        f->any = TRUE;
    return;
any:
    f->any = TRUE;
    f->hi = f->end = TRUE;
    memset(f->bits, 0xff, sizeof(f->bits));
}

/* whether the code from op i on always reaches the end of the expression or of a lookahead */
static BOOL lj_sure(LC *c, int i)
{
    int n;
    for (n = 0; n < 100; n++) {
        switch (c->ops[i].op) {
        case REOP_save_start:
        case REOP_save_end:
        case REOP_save_reset:
            i++;
            break;
        case REOP_goto:
            i = c->ops[i].target;
            break;
        case REOP_match:
        case REOP_lookahead_match:
        case REOP_negative_lookahead_match:
            return TRUE;
        default:
            return FALSE;
        }
    }
    return FALSE;
}

static BOOL lj_overlap(const LFirst *a, const LFirst *b)
{
    return (a->bits[0] & b->bits[0]) || (a->bits[1] & b->bits[1]) ||
        (a->bits[2] & b->bits[2]) || (a->bits[3] & b->bits[3]) || (a->hi && b->hi);
}

/* whether a loop over the op x that is followed by the op next never has to go back */
static BOOL lj_possessive(LC *c, int x, int next)
{
    LFirst f, g;
    const LSet *s = lj_set(c, x);
    if (lj_sure(c, next))
        return TRUE;
    lj_first(c, next, &f);
    if (f.any)
        return FALSE;
    memset(&g, 0, sizeof(g));
    memcpy(g.bits, s->bits, sizeof(g.bits));
    g.hi = s->hi != H_NONE;
    return !lj_overlap(&f, &g);
}

/* ---- tests of a unit ---- */

#define lj_unit_load(c, r, disp) \
    e_rmx(&(c)->j, 0, 0, (c)->unit == 1 ? 0x1b6 : 0x1b7, r, JR_END, JR_OFF, disp)

/* the number of runs of ones, and the first of them */
static int lj_runs(const uint64_t *b, int *lo, int *hi)
{
    int i, n = 0;
    for (i = 0; i < 256; i++) {
        if (BIT(b, i) && (i == 0 || !BIT(b, i - 1)) && ++n == 1)
            *lo = i;
        if (n == 1 && BIT(b, i) && (i == 255 || !BIT(b, i + 1)))
            *hi = i;
    }
    return n;
}

static void lj_in_range(LC *c, int lo, int hi, int yes, int no)
{
    Jit *j = &c->j;
    if (lo == hi) {
        e_alui(j, 0, X_CMP, RAX, lo);
        lj_either(c, CC_E, yes, no);
        return;
    }
    if (lo == 0) {
        e_alui(j, 0, X_CMP, RAX, hi);
    } else {
        e_lea(j, 0, RCX, RAX, -lo);
        e_alui(j, 0, X_CMP, RCX, hi - lo);
    }
    lj_either(c, CC_BE, yes, no);
}

static int lj_cold(LC *c, int kind, const LSet *s, int yes, int no, int back)
{
    LCold *d;
    if (!lj_room(c, &c->cold, c->ncold, &c->ccold, sizeof(c->cold[0])))
        return L_NONE;
    d = &c->cold[c->ncold++];
    memset(d, 0, sizeof(*d));
    d->kind = kind;
    if (s)
        d->s = *s;
    d->yes = yes;
    d->no = no;
    d->back = back;
    return d->at = lj_label(c);
}

/* goes to yes when the unit at disp from JR_OFF is in the set, else to no. One can be NEXT.
   It uses rax and rcx, and all registers but those of the run when s->hi is H_CALL. */
static void lj_test(LC *c, const LSet *s, int disp, int yes, int no)
{
    Jit *j = &c->j;
    uint64_t not[4];
    int i, lo, hi, end = -1, n = lj_count(s->bits);

    if (c->unit == 1) {
        if (n == 0 || n == 256) {
            lj_jmp(c, n ? yes : no);
            return;
        }
        for (i = 0; i < 4; i++)
            not[i] = ~s->bits[i];
        if (n == 1 || n == 255) {
            lj_runs(n == 1 ? s->bits : not, &lo, &hi);
            e_rmx(j, 0, 0, 0x80, 7, JR_END, JR_OFF, disp);
            e1(j, lo);
            lj_either(c, n == 1 ? CC_E : CC_NE, yes, no);
            return;
        }
        lj_unit_load(c, RAX, disp);
        if (lj_runs(s->bits, &lo, &hi) == 1) {
            lj_in_range(c, lo, hi, yes, no);
            return;
        }
        if (lj_runs(not, &lo, &hi) == 1) {
            lj_in_range(c, lo, hi, no, yes);
            return;
        }
    } else {
        if (n == 0 && s->hi == H_NONE) {
            lj_jmp(c, no);
            return;
        }
        if (n == 256 && s->hi == H_ALL) {
            lj_jmp(c, yes);
            return;
        }
        for (i = 0; i < 4; i++)
            not[i] = ~s->bits[i];
        lj_unit_load(c, RAX, disp);
        if (s->hi == H_NONE && lj_runs(s->bits, &lo, &hi) == 1) {
            lj_in_range(c, lo, hi, yes, no);
            return;
        }
        if (s->hi == H_ALL && lj_runs(not, &lo, &hi) == 1) {
            lj_in_range(c, lo, hi, no, yes);
            return;
        }
        if (n == 0 && s->hi == H_RANGES && s->n == 1) {
            lj_in_range(c, s->r[0], s->r[1], yes, no);
            return;
        }
        if (yes == NEXT)
            yes = end = lj_label(c);
        if (no == NEXT)
            no = end = lj_label(c);
        e_alui(j, 0, X_CMP, RAX, 255);
        lj_jcc(c, CC_A, s->hi == H_NONE ? no : s->hi == H_ALL ? yes :
               lj_cold(c, COLD_SET, s, yes, no, 0));
    }
    i = lj_table(c, s->bits);
    lj_data(c, 0, 0, 0xf6, 0, RAX, c->tab_label, i >> 3 << 8);
    e1(j, 1 << (i & 7));
    if (end >= 0) {
        lj_jcc(c, yes == end ? CC_E : CC_NE, yes == end ? no : yes);
        lj_bind(c, end);
    } else {
        lj_either(c, CC_NE, yes, no);
    }
}

/* ---- searches ---- */

/* pshufb xmm a, [label] or xmm b */
static void lj_shuffle(LC *c, int a, int b)
{
    Jit *j = &c->j;
    e1(j, 0x66);
    e1(j, 0x0f);
    e1(j, 0x38);
    e1(j, 0x00);
    e1(j, 0xc0 | a << 3 | b);
}

#define XV_LOAD(c, x, disp) e_rmx(&(c)->j, 0xf3, 0, 0x16f, x, JR_END, JR_OFF, disp)
#define XV_AND 0x1db
#define XV_OR 0x1eb
#define xv_data(c, op, x, label) lj_data(c, 0x66, 0, op, x, -1, label, 0)
#define xv_rr(c, op, a, b) e_rr(&(c)->j, 0x66, 0, op, a, b)

enum { SCAN_LITERAL, SCAN_FEW, SCAN_CLASS };
typedef struct LScan {
    int kind;
    int n;
    int at[2];           /* SCAN_LITERAL: the distances in bytes */
    int v[3], mask[3];
    int last;            /* the greatest distance */
    BOOL invert, check;  /* SCAN_CLASS */
    int low, high;       /* its tables */
    LSet s;
} LScan;

/* the 16 units or 8 units at off (the position, or the last ones of the string): a bit in eax
   for each byte that is found */
static void lj_scan_step(LC *c, const LScan *q, BOOL tail)
{
    Jit *j = &c->j;
    int eq = c->unit == 1 ? 0x174 : 0x175, i, d;

#define LOAD(x, disp) (tail ? e_rmx(j, 0xf3, 0, 0x16f, x, JR_END, -1, (disp) - 16 - q->last) \
                            : XV_LOAD(c, x, disp))
    switch (q->kind) {
    case SCAN_LITERAL:
        for (i = 0; i < q->n; i++) {
            d = q->at[i];
            LOAD(i, d);
            if (q->mask[i])
                xv_data(c, XV_OR, i, lj_bytes16(c, q->mask[i]));
            xv_data(c, eq, i, lj_bytes16(c, q->v[i]));
        }
        if (q->n == 2)
            xv_rr(c, XV_AND, 0, 1);
        break;
    case SCAN_FEW:
        LOAD(0, 0);
        for (i = 1; i < q->n; i++)
            xv_rr(c, 0x16f, i, 0);
        for (i = 0; i < q->n; i++)
            xv_data(c, eq, i, lj_bytes16(c, q->v[i]));
        for (i = 1; i < q->n; i++)
            xv_rr(c, XV_OR, 0, i);
        break;
    default:
        /* the bit of the upper half of the unit, among those of its lower half */
        LOAD(0, 0);
        xv_rr(c, 0x16f, 1, 0);
        xv_rr(c, 0x171, 2, 1); /* psrlw 4 */
        e1(j, 4);
        xv_data(c, XV_AND, 1, lj_bytes16(c, 0x0f));
        xv_data(c, 0x16f, 2, q->low);
        xv_data(c, 0x16f, 3, q->high);
        lj_shuffle(c, 2, 0);
        lj_shuffle(c, 3, 1);
        xv_rr(c, XV_AND, 2, 3);
        xv_rr(c, 0x1ef, 0, 0);
        xv_rr(c, 0x174, 0, 2);
        break;
    }
#undef LOAD
    e_rr(j, 0x66, 0, 0x1d7, RAX, 0);
    if (q->kind == SCAN_CLASS && !q->invert)
        e_alui(j, 0, X_XOR, RAX, 0xffff);
}

/* JR_OFF goes to the first place from it on that q finds, or to none */
static void lj_scan(LC *c, const LScan *q, int none)
{
    Jit *j = &c->j;
    int loop = lj_label(c), tail = lj_label(c), hit = lj_label(c), found = lj_label(c);

    lj_bind(c, loop);
    e_alui(j, 1, X_CMP, JR_OFF, -16 - q->last);
    lj_jcc(c, CC_G, tail);
    lj_scan_step(c, q, FALSE);
    e_rr(j, 0, 0, X_TEST, RAX, RAX);
    lj_jcc(c, CC_NE, hit);
    e_alui(j, 1, X_ADD, JR_OFF, 16);
    lj_poll(c);
    lj_jmp(c, loop);
    /* The last 16 bytes. They can start before the string, in its header: what is found
       before JR_OFF is shifted out. */
    lj_bind(c, tail);
    lj_scan_step(c, q, TRUE);
    e_lea(j, 0, RCX, JR_OFF, 16 + q->last);
    e_shiftcl(j, 5, RAX);
    e_rr(j, 0, 0, X_TEST, RAX, RAX);
    lj_jcc(c, CC_E, none);
    lj_bind(c, hit);
    e_rr(j, 0, 0, 0x1bc, RAX, RAX); /* bsf */
    e_rr(j, 0, 1, X_ADD, JR_OFF, RAX);
    if (q->check) {
        lj_test(c, &q->s, 0, found, NEXT);
        e_alui(j, 1, X_ADD, JR_OFF, c->unit);
        lj_jmp(c, loop);
    }
    lj_bind(c, found);
}

/* how to search for a unit of the set with SSE. FALSE when that does not work. */
static BOOL lj_scan_set(LC *c, const LSet *s, LScan *q)
{
    uint64_t b[4];
    uint8_t low[16], high[16];
    int i, n = lj_count(s->bits), above = 0;

    memset(q, 0, sizeof(*q));
    q->s = *s;
    if (n <= 3 && (c->unit == 1 || s->hi == H_NONE)) {
        q->kind = SCAN_FEW;
        for (i = 0; i < 256; i++) {
            if (BIT(s->bits, i))
                q->v[q->n++] = i;
        }
        return q->n > 0;
    }
    if (c->unit == 1 && n < 256) {
        q->kind = SCAN_CLASS;
        for (i = 128; i < 256; i++)
            above += BIT(s->bits, i);
        memcpy(b, s->bits, sizeof(b));
        if (above) {
            /* all units from 128 on are found, and then checked */
            q->invert = TRUE;
            q->check = above < 128;
            b[0] = ~b[0];
            b[1] = ~b[1];
        }
        memset(low, 0, 16);
        memset(high, 0, 16);
        for (i = 0; i < 128; i++) {
            if (BIT(b, i))
                low[i & 15] |= 1 << (i >> 4);
        }
        for (i = 0; i < 8; i++)
            high[i] = 1 << i;
        q->low = lj_bytes(c, low, 16);
        q->high = lj_bytes(c, high, 16);
        return TRUE;
    }
    return FALSE;
}

/* JR_OFF goes to the first unit of the set from it on, or to none, where it has any value */
static void lj_find(LC *c, const LSet *s, int none)
{
    Jit *j = &c->j;
    LScan q;
    int loop, found;

    if (lj_scan_set(c, s, &q)) {
        lj_scan(c, &q, none);
        return;
    }
    loop = lj_label(c);
    found = lj_label(c);
    e_rr(j, 0, 1, X_TEST, JR_OFF, JR_OFF);
    lj_jcc(c, CC_E, none);
    lj_bind(c, loop);
    lj_test(c, s, 0, found, NEXT);
    lj_poll(c);
    e_alui(j, 1, X_ADD, JR_OFF, c->unit);
    lj_jcc(c, CC_NE, loop);
    lj_jmp(c, none);
    lj_bind(c, found);
}

/* ---- pieces of ops ---- */

#define lj_fail(c, o) ((o)->flags & LO_PEND ? L_POP : L_ADV)
#define SLOT(i) ((i) * 4)

static void lj_flush(LC *c)
{
    if (c->adv)
        e_alui(&c->j, 1, X_ADD, JR_OFF, c->adv);
    c->adv = 0;
}

/* pushes the register r with a place */
static void lj_push(LC *c, int r, int label)
{
    Jit *j = &c->j;
    e_store(j, 0, r, JR_SP, 0);
    e_stim(j, 0, JR_SP, -1, 4, 0);
    lj_fix(c, label, FALSE);
    e_alui(j, 1, X_ADD, JR_SP, 8);
    c->slack += 8;
}

/* the old value of a slot, for a failure */
static void lj_keep(LC *c, int slot)
{
    e_load(&c->j, 0, RAX, JR_SLOT, SLOT(slot));
    lj_push(c, RAX, L_BASE + c->nops + slot);
}

/* the same for a register of a loop, which changes often: not when the entries above the last
   way back have its value. It looks at a few. */
static void lj_keep_once(LC *c, int slot)
{
    Jit *j = &c->j;
    int loop = lj_label(c), have = lj_label(c), push = lj_label(c);
    e_mov(j, 1, RCX, JR_SP);
    lj_bind(c, loop);
    e_load(j, 0, RAX, RCX, -4);
    e_rr(j, 0, 0, 0x81, X_NUM(X_CMP), RAX);
    e4(j, 0);
    lj_fix(c, L_BASE + c->nops + slot, FALSE);
    lj_jcc(c, CC_E, have);
    e_alui(j, 1, X_SUB, RCX, 8);
    e_lea(j, 1, RDX, RCX, 64);
    e_rr(j, 0, 1, X_CMP, RDX, JR_SP);
    lj_jcc(c, CC_BE, push);
    e_rr(j, 0, 0, 0x81, X_NUM(X_CMP), RAX);
    e4(j, 0);
    lj_fix(c, L_UNDO, FALSE);
    lj_jcc(c, CC_B, push);
    e_rr(j, 0, 0, 0x81, X_NUM(X_CMP), RAX);
    e4(j, 0);
    lj_fix(c, L_UNDO_END, FALSE);
    lj_jcc(c, CC_B, loop);
    lj_bind(c, push);
    lj_keep(c, slot);
    lj_bind(c, have);
}

/* the unit at the position is there, or the op fails */
static void lj_need(LC *c, int i)
{
    LOp *o = &c->ops[i];
    int n = 0, k;
    if (c->avail > 0)
        return;
    for (k = i; k < c->nops && n < 64; k++) {
        LOp *q = &c->ops[k];
        if (k > i && (q->flags & LO_LABEL))
            break;
        if (lj_is_unit(q->op)) {
            if (lj_set(c, k)->pairs)
                break;
            n++;
            if (q->flags & LO_PLUS)
                break;
        } else if (q->op != REOP_save_start && q->op != REOP_save_end &&
                   q->op != REOP_word_boundary && q->op != REOP_not_word_boundary) {
            break;
        }
    }
    if (n == 0)
        n = 1;
    e_alui(&c->j, 1, X_CMP, JR_OFF, -(c->adv + n * c->unit));
    lj_jcc(c, CC_G, lj_fail(c, o));
    c->avail = n;
}

/* the position was moved over a unit */
static void lj_read(LC *c)
{
    c->adv += c->unit;
    c->avail--;
    c->back++;
    c->upos++;
}

/* the ops from i on that read one given character each: several are compared at once. Returns
   how many, 0 when op i is another one. */
static int lj_literals(LC *c, int i)
{
    Jit *j = &c->j;
    int v[4], mask[4], n, k, max = 4 / c->unit;
    uint32_t value = 0, m = 0;

    for (n = 0; n < max && n < c->avail; n++) {
        LOp *o = &c->ops[i + n];
        if (!lj_is_unit(o->op) || (o->flags & LO_PLUS) || (n && (o->flags & LO_LABEL)))
            break;
        if (c->straight && c->upos + n < 32 && (c->known >> (c->upos + n) & 1))
            break;
        v[n] = lj_set(c, i + n)->pairs ? -1 : lj_single(lj_set(c, i + n), &mask[n]);
        if (v[n] < 0)
            break;
    }
    if (n == 3)
        n = 2;
    if (n == 0 || (n == 1 && c->unit == 1 && !mask[0]))
        return 0;
    for (k = 0; k < n; k++) {
        value |= (uint32_t)v[k] << (k * 8 * c->unit);
        m |= (uint32_t)mask[k] << (k * 8 * c->unit);
    }
    if (n * c->unit == 4 && !m) {
        e_rmx(j, 0, 0, 0x81, X_NUM(X_CMP), JR_END, JR_OFF, c->adv);
        e4(j, value);
    } else {
        k = n * c->unit;
        e_rmx(j, 0, 0, k == 4 ? 0x8b : k == 2 ? 0x1b7 : 0x1b6, RAX, JR_END, JR_OFF, c->adv);
        if (m)
            e_alui(j, 0, X_OR, RAX, m);
        e_alui(j, 0, X_CMP, RAX, value);
    }
    lj_jcc(c, CC_NE, lj_fail(c, &c->ops[i]));
    for (k = 0; k < n; k++)
        lj_read(c);
    return n;
}

/* an op that reads one unit */
static void lj_unit_op(LC *c, int i)
{
    LOp *o = &c->ops[i];
    Jit *j = &c->j;
    LSet s = *lj_set(c, i);
    int fail = lj_fail(c, o), l;

    if (s.pairs) {
        /* a character of two units: C reads it */
        lj_need(c, i);
        lj_flush(c);
        l = lj_label(c);
        lj_unit_load(c, RAX, 0);
        e_alui(j, 0, X_AND, RAX, 0xf800);
        e_alui(j, 0, X_CMP, RAX, 0xd800);
        lj_jcc(c, CC_E, lj_cold(c, COLD_PAIR, &s, 0, fail, l));
        lj_test(c, &s, 0, NEXT, fail);
        e_alui(j, 1, X_ADD, JR_OFF, c->unit);
        lj_bind(c, l);
        c->avail = 0;
        c->back = 1;
        c->upos = 99;
        return;
    }
    if (!(c->straight && c->upos < 32 && (c->known >> c->upos & 1))) {
        lj_need(c, i);
        lj_test(c, &s, c->adv, NEXT, fail);
    }
    lj_read(c);
}

/* the loop over the op x from the position on, and then op next */
static void lj_run_of(LC *c, int x, int next, BOOL pend)
{
    Jit *j = &c->j;
    LSet s = *lj_set(c, x), not;
    LFirst f;
    BOOL keep = !lj_possessive(c, x, next);
    int done = lj_label(c), loop, retry, none, again, i, n;

    lj_flush(c);
    if (keep)
        e_store(j, 0, JR_OFF, JR_SP, 0);
    n = lj_count(s.bits);
    if (n == 256 && (c->unit == 1 || s.hi == H_ALL)) {
        e_movi(j, JR_OFF, 0);
    } else if (n >= 128 && (c->unit == 1 || (s.hi == H_ALL && n >= 253))) {
        /* most units: search for the others */
        memset(&not, 0, sizeof(not));
        for (i = 0; i < 4; i++)
            not.bits[i] = ~s.bits[i];
        none = lj_label(c);
        lj_find(c, &not, none);
        lj_jmp(c, done);
        lj_bind(c, none);
        e_movi(j, JR_OFF, 0);
    } else {
        loop = lj_label(c);
        e_rr(j, 0, 1, X_TEST, JR_OFF, JR_OFF);
        lj_jcc(c, CC_E, done);
        lj_bind(c, loop);
        lj_test(c, &s, 0, NEXT, done);
        lj_poll(c);
        e_alui(j, 1, X_ADD, JR_OFF, c->unit);
        lj_jcc(c, CC_NE, loop);
    }
    lj_bind(c, done);
    c->adv = c->avail = c->back = 0;
    c->straight = FALSE;
    if (!keep)
        return;
    /* the entry: where the loop started, and where it is */
    e_rm(j, 0, 0, X_CMP, JR_OFF, JR_SP, 0);
    lj_jcc(c, CC_E, L_BASE + next);
    retry = lj_label(c);
    e_alui(j, 1, X_ADD, JR_SP, 8);
    lj_push(c, JR_OFF, retry);
    c->slack += 8;
    lj_jmp(c, L_BASE + next);
    /* one unit less, or more when what follows cannot start there */
    lj_bind(c, retry);
    lj_first(c, next, &f);
    e_rm(j, 0, 1, 0x63, RDX, JR_SP, -8);
    again = lj_label(c);
    loop = lj_label(c);
    lj_bind(c, again);
    lj_poll(c);
    e_alui(j, 1, X_SUB, JR_OFF, c->unit);
    if (!f.any && lj_count(f.bits) < 250) {
        none = lj_label(c);
        e_rr(j, 0, 1, X_CMP, JR_OFF, RDX);
        lj_jcc(c, CC_L, none);
        lj_from_first(&s, &f);
        lj_test(c, &s, 0, loop, again);
        lj_bind(c, none);
        e_alui(j, 1, X_SUB, JR_SP, 8);
        lj_jmp(c, L_POP);
        lj_bind(c, loop);
    }
    e_rr(j, 0, 1, X_CMP, JR_OFF, RDX);
    none = lj_label(c);
    lj_jcc(c, CC_E, none);
    e_store(j, 0, JR_OFF, JR_SP, 0);
    e_alui(j, 1, X_ADD, JR_SP, 8);
    lj_jmp(c, L_BASE + next);
    lj_bind(c, none);
    e_alui(j, 1, X_SUB, JR_SP, 8);
    lj_jmp(c, L_BASE + next);
}

/* whether the next unit decides between the ways from the ops a and b on */
static BOOL lj_decides(LC *c, int a, int b, LFirst *fa, LFirst *fb)
{
    lj_first(c, a, fa);
    lj_first(c, b, fb);
    return !fa->any && !fb->any && !lj_overlap(fa, fb) && !(fa->end && fb->end);
}

/* the way from a on, and b when that fails. JR_OFF is the position. */
static void lj_split(LC *c, int a, int b)
{
    Jit *j = &c->j;
    LFirst fa, fb;
    LSet s;
    int la = L_BASE + a, lb = L_BASE + b, resume, push;
    BOOL avail = c->avail > 0;

    if (lj_sure(c, a)) {
        lj_jmp(c, la);
        return;
    }
    if (lj_decides(c, a, b, &fa, &fb)) {
        if (!avail) {
            e_rr(j, 0, 1, X_TEST, JR_OFF, JR_OFF);
            lj_jcc(c, CC_E, fa.end ? la : lb);
        }
        if (lj_count(fa.bits) + fa.hi <= lj_count(fb.bits) + fb.hi) {
            lj_from_first(&s, &fa);
            lj_test(c, &s, 0, la, lb);
        } else {
            lj_from_first(&s, &fb);
            lj_test(c, &s, 0, lb, la);
        }
        return;
    }
    push = lj_label(c);
    resume = lj_label(c);
    if (!fa.any && lj_count(fa.bits) < 200) {
        /* not a */
        if (!avail) {
            e_rr(j, 0, 1, X_TEST, JR_OFF, JR_OFF);
            lj_jcc(c, CC_E, fa.end ? push : lb);
        }
        lj_from_first(&s, &fa);
        lj_test(c, &s, 0, NEXT, lb);
        avail = TRUE;
        if (fb.any || lj_count(fb.bits) >= 200)
            goto both;
    }
    if (!fb.any && lj_count(fb.bits) < 200) {
        /* not b */
        if (!avail) {
            e_rr(j, 0, 1, X_TEST, JR_OFF, JR_OFF);
            lj_jcc(c, CC_E, fb.end ? push : la);
        }
        lj_from_first(&s, &fb);
        lj_test(c, &s, 0, NEXT, la);
    }
both:
    lj_bind(c, push);
    lj_push(c, JR_OFF, resume);
    lj_jmp(c, la);
    lj_bind(c, resume);
    lj_poll(c);
    lj_jmp(c, lb);
}

/* The alternatives of a chain of n splits that start at op i, in the order in which they are
   tried. When one of them can start with anything, its number, else -1. */
static int lj_chain_ways(LC *c, int i, int n, LFirst *f, int *way)
{
    int k;
    for (k = 0; k <= n; k++) {
        way[k] = k == 0 ? i + n : c->ops[i + n - k].target;
        lj_first(c, way[k], &f[k]);
        if (f[k].any || f[k].end)
            return k;
    }
    return -1;
}

typedef struct LChain {
    LFirst f[LCHAIN_MAX + 1];
    int way[LCHAIN_MAX + 1];
    uint8_t of[257];         /* the list of each unit, and of those from 256 on */
    int nlist;
    uint64_t list[LCHAIN_WAYS][LCHAIN_MAX / 64 + 1];
} LChain;

/* The lists of ways that a chain has. -1, or when it does not work as a chain, how many of its
   splits are to be passed before another try. */
static int lj_chain(LC *c, int i, int n, LChain *h)
{
    uint64_t w[LCHAIN_MAX / 64 + 1];
    int u, k, l;
    k = lj_chain_ways(c, i, n, h->f, h->way);
    if (k >= 0)
        return k ? n - k + 1 : n;
    h->nlist = 0;
    for (u = 0; u <= 256; u++) {
        memset(w, 0, sizeof(w));
        for (k = 0; k <= n; k++) {
            if (u < 256 ? BIT(h->f[k].bits, u) : h->f[k].hi)
                w[k >> 6] |= (uint64_t)1 << (k & 63);
        }
        for (l = 0; l < h->nlist && memcmp(h->list[l], w, sizeof(w)); l++)
            ;
        if (l == h->nlist) {
            if (l == LCHAIN_WAYS)
                return n;
            memcpy(h->list[h->nlist++], w, sizeof(w));
        }
        h->of[u] = l;
    }
    return -1;
}

static int lj_list_size(const uint64_t *w)
{
    int i, n = 0;
    for (i = 0; i <= LCHAIN_MAX / 64; i++)
        n += __builtin_popcountll(w[i]);
    return n;
}

static void lj_chain_op(LC *c, int i, LChain *h)
{
    Jit *j = &c->j;
    LOp *o = &c->ops[i];
    int n = o->x, l, k, first, fail = lj_fail(c, o), go[LCHAIN_WAYS], resume, high;
    uint32_t offsets[LCHAIN_WAYS] = { 0 }, slack = c->slack, most = 0;

    lj_chain(c, i, n, h);
    lj_need(c, i);
    lj_flush(c);
    for (l = 0; l < h->nlist; l++)
        go[l] = lj_label(c);
    lj_unit_load(c, RAX, 0);
    if (c->unit == 2) {
        high = h->of[256];
        e_alui(j, 0, X_CMP, RAX, 255);
        lj_jcc(c, CC_A, go[high]);
    }
    lj_data(c, 0, 0, 0x1b6, RAX, RAX, lj_bytes(c, h->of, 256), 0);
    /* the offsets are in the code, right after the jump */
    first = lj_label(c);
    e_shift(j, 4, RAX, 2);
    lj_data(c, 0, 0, 0x8b, RAX, RAX, first, 0);
    e_rr(j, 0, 1, X_ADD, RAX, JR_CODE);
    e1(j, 0xff);
    e1(j, 0xe0);
    lj_bind(c, first);
    for (l = 0; l < h->nlist; l++) {
        e4(j, offsets[l]);
        lj_fix(c, go[l], FALSE);
    }
    for (l = 0; l < h->nlist; l++) {
        lj_bind(c, go[l]);
        if (j->end - j->p < 8192) {
            c->failed = TRUE;
            return;
        }
        c->slack = slack;
        first = -1;
        for (k = n; k >= 0; k--) {
            if (!(h->list[l][k >> 6] >> (k & 63) & 1))
                continue;
            if (first >= 0) {
                /* entries share the code that goes on with their way */
                resume = L_BASE + c->nops + c->nslots + first;
                lj_push(c, JR_OFF, resume);
            }
            first = h->way[k];
        }
        lj_jmp(c, first < 0 ? fail : L_BASE + first);
        if (c->slack - slack > most)
            most = c->slack - slack;
    }
    c->slack = slack + most;
}

/* \b and \B */
static void lj_word(LC *c, int i)
{
    Jit *j = &c->j;
    LOp *o = &c->ops[i];
    BOOL fold = o->op == REOP_word_boundary_i || o->op == REOP_not_word_boundary_i;
    BOOL want = o->op == REOP_word_boundary || o->op == REOP_word_boundary_i;
    int fail = lj_fail(c, o), next = -1, l, t, k, d, side;
    LSet w;
    LFirst f, g;

    memset(&w, 0, sizeof(w));
    memset(&g, 0, sizeof(g));
    for (k = 0; k < 256; k++)
        w.bits[k >> 6] |= (uint64_t)(lre_is_word_byte(k) != 0) << (k & 63);
    memcpy(g.bits, w.bits, sizeof(g.bits));
    g.hi = fold;
    /* What follows can need a unit of a word, or another one. It fails when that is not so. */
    lj_first(c, i + 1, &f);
    if (!f.any) {
        if (!lj_overlap(&f, &g)) {
            next = 0;
        } else if (!f.end && !f.hi) {
            for (k = 0; k < 4 && !(f.bits[k] & ~w.bits[k]); k++)
                ;
            if (k == 4)
                next = 1;
        }
    }
    t = lj_table(c, w.bits);
    for (side = 0; side < 2; side++) {
        int r = side ? RDX : RCX;
        if (side && next >= 0)
            break;
        l = lj_label(c);
        e_movi(j, r, 0);
        d = c->adv;
        if (side) {
            if (c->avail <= 0) {
                e_alui(j, 1, X_CMP, JR_OFF, -d);
                lj_jcc(c, CC_E, l);
            }
        } else {
            if (c->back <= 0) {
                e_lea(j, 1, RAX, JR_OFF, d);
                e_rr(j, 0, 1, X_CMP, RAX, JR_START);
                lj_jcc(c, CC_E, l);
            }
            d -= c->unit;
        }
        lj_unit_load(c, RAX, d);
        if (c->unit == 2) {
            e_alui(j, 0, X_CMP, RAX, 255);
            if (fold) {
                k = lj_cold(c, COLD_WORD, NULL, r, 1 << (t & 7), l);
                lj_jcc(c, CC_A, k);
            } else {
                lj_jcc(c, CC_A, l);
            }
        }
        lj_data(c, 0, 0, 0x1b6, r, RAX, c->tab_label, t >> 3 << 8);
        lj_bind(c, l);
    }
    if (next < 0)
        e_rr(j, 0, 0, X_XOR, RCX, RDX);
    e_rr(j, 0, 0, 0xf7, 0, RCX);
    e4(j, 1 << (t & 7));
    /* now it is not zero when the sides are different, or when the left one is a word */
    lj_jcc(c, (next == 1) != want ? CC_E : CC_NE, fail);
}

/* compares the position with a register */
static void lj_cmp_pos(LC *c, int r)
{
    if (c->adv == 0) {
        e_rr(&c->j, 0, 1, X_CMP, JR_OFF, r);
    } else {
        e_lea(&c->j, 1, RAX, JR_OFF, c->adv);
        e_rr(&c->j, 0, 1, X_CMP, RAX, r);
    }
}
static int lj_pos(LC *c)
{
    if (c->adv == 0)
        return JR_OFF;
    e_lea(&c->j, 0, RAX, JR_OFF, c->adv);
    return RAX;
}

/* ^, $ with m: a unit that ends a line is at disp */
static void lj_line(LC *c, int disp, int fail)
{
    LSet s;
    memset(&s, 0, sizeof(s));
    s.bits[0] = 1 << '\n' | 1 << '\r';
    if (c->unit == 2) {
        s.hi = H_RANGES;
        s.n = 1;
        s.r[0] = CP_LS;
        s.r[1] = CP_PS;
    }
    lj_test(c, &s, disp, NEXT, fail);
}

/* the slots that the ops from a to b change, each once: kept for a failure */
static void lj_keep_all(LC *c, int a, int b)
{
    uint64_t done[LRE_JIT_SLOTS / 64 + 1];
    int i, k, n, n1;
    memset(done, 0, sizeof(done));
#define KEEP(s) do { int s_ = (s); if (!(done[s_ >> 6] >> (s_ & 63) & 1)) { \
        done[s_ >> 6] |= (uint64_t)1 << (s_ & 63); lj_keep(c, s_); } } while (0)
    for (i = a; i < b; i++) {
        const uint8_t *pc = c->code + c->ops[i].pc;
        if (c->j.end - c->j.p < 4096) {
            c->failed = TRUE;
            return;
        }
        switch (pc[0]) {
        case REOP_save_start:
        case REOP_save_end:
            KEEP(2 * get_u16(pc + 1) + pc[0] - REOP_save_start);
            break;
        case REOP_save_reset:
            n = 2 * get_u16(pc + 1);
            n1 = 2 * get_u16(pc + 3) + 1;
            for (k = n; k <= n1; k++) {
                if (c->j.end - c->j.p < 4096) {
                    c->failed = TRUE;
                    return;
                }
                KEEP(k);
            }
            break;
        case REOP_set_i32:
        case REOP_set_char_pos:
        case REOP_loop:
        case REOP_loop_split_goto_first:
        case REOP_loop_split_next_first:
        case REOP_loop_check_adv_split_goto_first:
        case REOP_loop_check_adv_split_next_first:
            KEEP(2 * c->captures + pc[1]);
            break;
        }
    }
#undef KEEP
}

#define NOT_SET 1 /* a capture without a position */

static void lj_save(LC *c, LOp *o, int slot)
{
    if (o->flags & LO_PEND)
        lj_keep(c, slot);
    e_store(&c->j, 0, lj_pos(c), JR_SLOT, SLOT(slot));
    c->saved[slot >> 6] |= (uint64_t)1 << (slot & 63);
}

/* compiles op i and returns the next one that is not compiled yet */
static int lj_op(LC *c, int i, LChain *chain)
{
    Jit *j = &c->j;
    LOp *o = &c->ops[i];
    const uint8_t *pc = c->code + o->pc;
    BOOL pend = (o->flags & LO_PEND) != 0;
    int fail = lj_fail(c, o), k, n, slot, l;

    if (o->flags & LO_STAR) {
        lj_run_of(c, i + 1, i + 3, pend);
        return i + 3;
    }
    if (o->flags & LO_CHAIN) {
        lj_chain_op(c, i, chain);
        return i + o->x;
    }
    if (lj_is_unit(o->op)) {
        if (!lj_set(c, i)->pairs) {
            if (!(c->straight && c->upos < 32 && (c->known >> c->upos & 1)))
                lj_need(c, i);
            n = lj_literals(c, i);
            if (n)
                return i + n;
        }
        lj_unit_op(c, i);
        if (o->flags & LO_PLUS) {
            lj_run_of(c, i, i + 2, pend);
            return i + 2;
        }
        return i + 1;
    }
    switch (o->op) {
    case REOP_match:
        lj_jmp(c, L_MATCH);
        break;
    case REOP_split_goto_first:
        lj_flush(c);
        lj_split(c, o->target, i + 1);
        break;
    case REOP_split_next_first:
        lj_flush(c);
        lj_split(c, i + 1, o->target);
        break;
    case REOP_goto:
        lj_flush(c);
        lj_jmp(c, L_BASE + o->target);
        break;
    case REOP_save_start:
    case REOP_save_end:
        slot = 2 * get_u16(pc + 1) + o->op - REOP_save_start;
        if (slot == 0)
            break; /* JR_FROM */
        if (slot == 1)
            e_store(j, 0, lj_pos(c), JR_SLOT, SLOT(1));
        else
            lj_save(c, o, slot);
        break;
    case REOP_save_reset:
        n = 2 * get_u16(pc + 3) + 1;
        for (slot = 2 * get_u16(pc + 1); slot <= n; slot++) {
            if (c->straight && !(c->saved[slot >> 6] >> (slot & 63) & 1))
                continue;
            if (j->end - j->p < 4096) {
                c->failed = TRUE;
                break;
            }
            if (pend)
                lj_keep(c, slot);
            e_stim(j, 0, JR_SLOT, -1, SLOT(slot), NOT_SET);
        }
        break;
    case REOP_set_i32:
        slot = 2 * c->captures + pc[1];
        if (pend)
            lj_keep_once(c, slot);
        e_stim(j, 0, JR_SLOT, -1, SLOT(slot), get_u32(pc + 2));
        break;
    case REOP_set_char_pos:
        slot = 2 * c->captures + pc[1];
        if (pend)
            lj_keep_once(c, slot);
        e_store(j, 0, lj_pos(c), JR_SLOT, SLOT(slot));
        break;
    case REOP_check_advance:
        slot = 2 * c->captures + pc[1];
        e_rm(j, 0, 0, X_CMP, lj_pos(c), JR_SLOT, SLOT(slot));
        lj_jcc(c, CC_E, fail);
        break;
    case REOP_loop:
        lj_flush(c);
        slot = 2 * c->captures + pc[1];
        if (pend)
            lj_keep_once(c, slot);
        e_alumi(j, 0, X_SUB, JR_SLOT, -1, SLOT(slot), 1);
        lj_jcc(c, CC_NE, L_BASE + o->target);
        break;
    case REOP_loop_split_goto_first:
    case REOP_loop_split_next_first:
    case REOP_loop_check_adv_split_goto_first:
    case REOP_loop_check_adv_split_next_first:
        lj_flush(c);
        slot = 2 * c->captures + pc[1];
        if (pend)
            lj_keep_once(c, slot);
        e_load(j, 0, RAX, JR_SLOT, SLOT(slot));
        e_alui(j, 0, X_SUB, RAX, 1);
        e_store(j, 0, RAX, JR_SLOT, SLOT(slot));
        e_alui(j, 0, X_CMP, RAX, get_u32(pc + 2));
        lj_jcc(c, CC_A, L_BASE + o->target);
        if (o->op >= REOP_loop_check_adv_split_goto_first) {
            l = lj_label(c);
            lj_jcc(c, CC_E, l);
            e_rm(j, 0, 0, X_CMP, JR_OFF, JR_SLOT, SLOT(slot + 1));
            lj_jcc(c, CC_E, fail);
            lj_bind(c, l);
        }
        e_rr(j, 0, 0, X_TEST, RAX, RAX);
        lj_jcc(c, CC_E, L_BASE + i + 1);
        if (o->op == REOP_loop_split_goto_first || o->op == REOP_loop_check_adv_split_goto_first)
            lj_split(c, o->target, i + 1);
        else
            lj_split(c, i + 1, o->target);
        break;
    case REOP_line_start:
    case REOP_line_start_m:
        if (o->op == REOP_line_start && c->back > 0) {
            lj_jmp(c, fail);
            break;
        }
        l = lj_label(c);
        if (c->back <= 0) {
            lj_cmp_pos(c, JR_START);
            if (o->op == REOP_line_start) {
                lj_jcc(c, CC_NE, fail);
                break;
            }
            lj_jcc(c, CC_E, l);
        }
        lj_line(c, c->adv - c->unit, fail);
        lj_bind(c, l);
        break;
    case REOP_line_end:
    case REOP_line_end_m:
        e_alui(j, 1, X_CMP, JR_OFF, -c->adv);
        if (o->op == REOP_line_end) {
            lj_jcc(c, CC_NE, fail);
            break;
        }
        l = lj_label(c);
        lj_jcc(c, CC_E, l);
        lj_line(c, c->adv, fail);
        lj_bind(c, l);
        break;
    case REOP_word_boundary:
    case REOP_word_boundary_i:
    case REOP_not_word_boundary:
    case REOP_not_word_boundary_i:
        lj_word(c, i);
        break;
    case REOP_prev:
        if (c->back <= 0) {
            lj_cmp_pos(c, JR_START);
            lj_jcc(c, CC_E, fail);
        }
        if (c->type == 2) {
            /* over both units of a pair */
            lj_flush(c);
            e_alui(j, 1, X_SUB, JR_OFF, 2);
            l = lj_label(c);
            lj_unit_load(c, RAX, 0);
            e_alui(j, 0, X_AND, RAX, 0xfc00);
            e_alui(j, 0, X_CMP, RAX, 0xdc00);
            lj_jcc(c, CC_NE, l);
            e_rr(j, 0, 1, X_CMP, JR_OFF, JR_START);
            lj_jcc(c, CC_E, l);
            lj_unit_load(c, RAX, -2);
            e_alui(j, 0, X_AND, RAX, 0xfc00);
            e_alui(j, 0, X_CMP, RAX, 0xd800);
            lj_jcc(c, CC_NE, l);
            e_alui(j, 1, X_SUB, JR_OFF, 2);
            lj_bind(c, l);
            c->back = 0;
            c->avail = 0;
        } else {
            c->adv -= c->unit;
            c->back--;
            c->avail++;
        }
        c->upos = 99;
        break;
    case REOP_back_reference:
    case REOP_back_reference_i:
    case REOP_backward_back_reference:
    case REOP_backward_back_reference_i:
        lj_flush(c);
        e_mov(j, 1, RDI, JR_RUN);
        e_movp(j, RSI, pc);
        e_mov(j, 1, RDX, JR_OFF);
        lj_call(c, lj_back_reference);
        e_alui(j, 1, X_CMP, RAX, 1);
        lj_jcc(c, CC_E, fail);
        lj_jcc(c, CC_G, L_TIMEOUT);
        e_mov(j, 1, JR_OFF, RAX);
        c->avail = c->back = 0;
        c->upos = 99;
        break;
    case REOP_lookahead:
    case REOP_negative_lookahead:
        lj_flush(c);
        if (pend)
            lj_keep_all(c, i + 1, o->mate);
        e_mov(j, 1, RAX, JR_SP);
        e_rr(j, 0, 1, X_SUB, RAX, JR_SLOT);
        e_store(j, 0, RAX, JR_SLOT, SLOT(o->x));
        if (o->op == REOP_lookahead)
            e_store(j, 0, JR_OFF, JR_SLOT, SLOT(o->x + 1));
        else
            lj_push(c, JR_OFF, L_BASE + o->target);
        break;
    case REOP_lookahead_match:
    case REOP_negative_lookahead_match:
        e_load(j, 0, JR_SP, JR_SLOT, SLOT(o->x));
        e_rr(j, 0, 1, X_ADD, JR_SP, JR_SLOT);
        if (o->op == REOP_lookahead_match) {
            e_rm(j, 0, 1, 0x63, JR_OFF, JR_SLOT, SLOT(o->x + 1));
            lj_jmp(c, L_BASE + c->ops[o->mate].target);
        } else {
            lj_jmp(c, lj_fail(c, &c->ops[o->mate]));
        }
        break;
    default:
        c->failed = TRUE;
        break;
    }
    return i + 1;
}

/* whether the code goes on with the op after i */
static BOOL lj_falls(const LOp *o)
{
    switch (o->op) {
    case REOP_match:
    case REOP_goto:
    case REOP_split_goto_first:
    case REOP_split_next_first:
    case REOP_loop_split_goto_first:
    case REOP_loop_split_next_first:
    case REOP_loop_check_adv_split_goto_first:
    case REOP_loop_check_adv_split_next_first:
    case REOP_lookahead_match:
    case REOP_negative_lookahead_match:
        return FALSE;
    default:
        return TRUE;
    }
}

/* ---- the analysis ---- */

static BOOL lj_decode(LC *c)
{
    uint32_t len = get_u32(c->bc + RE_HEADER_BYTECODE_LEN), pc;
    int32_t *at;
    int i, n = 0, depth = 0, t, units = 0, open[32];

    for (pc = 0; pc < len; pc += lre_op_size(c->code + pc)) {
        n++;
        units += lj_is_unit(c->code[pc]);
    }
    if (n > LRE_JIT_OPS || len > 1 << 20)
        return FALSE;
    c->nops = n;
    c->ops = lre_realloc(c->opaque, NULL, sizeof(LOp) * n);
    c->seen = lre_realloc(c->opaque, NULL, n);
    c->todo = lre_realloc(c->opaque, NULL, sizeof(int32_t) * (n + 301));
    c->sets = lre_realloc(c->opaque, NULL, sizeof(LSet) * (units + 1));
    at = lre_realloc(c->opaque, NULL, sizeof(int32_t) * len);
    if (!c->ops || !c->seen || !c->todo || !c->sets || !at) {
        c->failed = TRUE;
        lre_realloc(c->opaque, at, 0);
        return FALSE;
    }
    for (pc = 0, i = 0; pc < len; pc += lre_op_size(c->code + pc), i++) {
        c->ops[i] = (LOp){ .pc = pc, .target = -1, .op = c->code[pc], .mate = -1 };
        at[pc] = i;
        if (lj_is_unit(c->code[pc])) {
            c->ops[i].x = --units;
            lj_make_set(c, c->code + pc, &c->sets[units]);
        }
    }
    for (i = 0; i < n; i++) {
        LOp *o = &c->ops[i];
        t = lre_jump_field(o->op);
        if (t)
            o->target = at[lre_op_jump(c->code, o->pc)];
        if (o->op == REOP_lookahead || o->op == REOP_negative_lookahead) {
            if (depth == countof(open))
                break;
            open[depth++] = i;
            o->x = c->nslots;
            c->nslots += 2;
        } else if (o->op == REOP_lookahead_match || o->op == REOP_negative_lookahead_match) {
            o->mate = open[--depth];
            o->x = c->ops[o->mate].x;
            c->ops[o->mate].mate = i;
        }
    }
    lre_realloc(c->opaque, at, 0);
    return i == n;
}

static void lj_mark(LC *c, int from, int to)
{
    c->ops[to].flags |= to <= from ? LO_LABEL | LO_HEAD : LO_LABEL;
}

static BOOL lj_flow(LC *c, int to, BOOL pend)
{
    uint8_t f = c->ops[to].flags, g = f | LO_REACH | (pend ? LO_PEND : 0);
    c->ops[to].flags = g;
    return f != g;
}

static BOOL lj_simple(LC *c, int i)
{
    return lj_is_unit(c->ops[i].op) && !lj_set(c, i)->pairs;
}

/* finds the loops and the chains, and what reaches each op */
static BOOL lj_analyze(LC *c, LChain *chain)
{
    int i, k, n, l, chain_from = 0;
    BOOL change = TRUE;
    LOp *o;
    LFirst fa, fb;

    for (i = c->first_op; i < c->nops; i++) {
        o = &c->ops[i];
        if (o->target >= 0)
            c->ops[o->target].flags |= LO_LABEL;
    }
    for (i = c->first_op; i < c->nops; i++) {
        o = &c->ops[i];
        if (o->op == REOP_split_next_first && o->target == i + 3 && lj_simple(c, i + 1) &&
            c->ops[i + 2].op == REOP_goto && c->ops[i + 2].target == i &&
            !(c->ops[i + 1].flags & LO_LABEL) && !(c->ops[i + 2].flags & LO_LABEL)) {
            o->flags |= LO_STAR;
            i += 2;
        } else if (lj_is_unit(o->op) && i + 1 < c->nops &&
                   c->ops[i + 1].op == REOP_split_goto_first && c->ops[i + 1].target == i &&
                   !(c->ops[i + 1].flags & LO_LABEL) && lj_simple(c, i)) {
            o->flags |= LO_PLUS;
            i++;
        } else if (o->op == REOP_split_next_first) {
            for (n = 1; n < LCHAIN_MAX && c->ops[i + n].op == REOP_split_next_first &&
                     !(c->ops[i + n].flags & LO_LABEL); n++)
                ;
            /* the last one can be the start of x* */
            if (n >= 2 && i >= chain_from && (l = lj_chain(c, i, n, chain)) >= 0)
                chain_from = i + l;
            if (n >= 2 && i >= chain_from) {
                o->flags |= LO_CHAIN;
                o->x = n;
                for (l = 0; l < chain->nlist; l++) {
                    if (lj_list_size(chain->list[l]) > 1)
                        o->flags |= LO_PUSH;
                }
                i += n - 1;
            } else if (!lj_sure(c, i + 1) && !lj_decides(c, i + 1, o->target, &fa, &fb)) {
                o->flags |= LO_PUSH;
            }
        } else if (o->op == REOP_split_goto_first) {
            if (!lj_sure(c, o->target) && !lj_decides(c, o->target, i + 1, &fa, &fb))
                o->flags |= LO_PUSH;
        } else if (o->op >= REOP_loop_split_goto_first &&
                   o->op <= REOP_loop_check_adv_split_next_first) {
            if (!lj_decides(c, o->target, i + 1, &fa, &fb))
                o->flags |= LO_PUSH;
        }
    }
    for (i = c->first_op; i < c->nops; i++)
        c->ops[i].flags &= ~LO_LABEL;
    c->ops[c->first_op].flags |= LO_REACH;
    while (change) {
        change = FALSE;
        for (i = c->first_op; i < c->nops; i++) {
            BOOL p, q;
            int a, b;
            o = &c->ops[i];
            if (!(o->flags & LO_REACH))
                continue;
            p = (o->flags & LO_PEND) != 0;
            q = p || (o->flags & LO_PUSH);
            if (o->flags & (LO_STAR | LO_PLUS)) {
                n = o->flags & LO_STAR ? i + 3 : i + 2;
                c->ops[n].flags |= LO_LABEL;
                change |= lj_flow(c, n, p || !lj_possessive(c, o->flags & LO_STAR ? i + 1 : i, n));
                continue;
            }
            if (o->flags & LO_CHAIN) {
                for (k = 0; k <= o->x; k++) {
                    n = k == 0 ? i + o->x : c->ops[i + o->x - k].target;
                    c->ops[n].flags |= LO_LABEL;
                    change |= lj_flow(c, n, q);
                }
                continue;
            }
            switch (o->op) {
            case REOP_match:
            case REOP_lookahead_match:
            case REOP_negative_lookahead_match:
                break;
            case REOP_goto:
                lj_mark(c, i, o->target);
                change |= lj_flow(c, o->target, p);
                break;
            case REOP_split_goto_first:
            case REOP_split_next_first:
            case REOP_loop_split_goto_first:
            case REOP_loop_split_next_first:
            case REOP_loop_check_adv_split_goto_first:
            case REOP_loop_check_adv_split_next_first:
                a = o->target;
                b = i + 1;
                if (o->op != REOP_split_goto_first && o->op != REOP_loop_split_goto_first &&
                    o->op != REOP_loop_check_adv_split_goto_first) {
                    a = i + 1;
                    b = o->target;
                }
                lj_mark(c, i, a);
                lj_mark(c, i, b);
                change |= lj_flow(c, a, q);
                change |= lj_flow(c, b, p);
                break;
            case REOP_loop:
                lj_mark(c, i, o->target);
                change |= lj_flow(c, o->target, p);
                change |= lj_flow(c, i + 1, p);
                break;
            case REOP_lookahead:
            case REOP_negative_lookahead:
                lj_mark(c, i, o->target);
                change |= lj_flow(c, i + 1, p || o->op == REOP_negative_lookahead);
                change |= lj_flow(c, o->target, p);
                break;
            default:
                change |= lj_flow(c, i + 1, p);
                break;
            }
        }
    }
    return !c->failed;
}

/* ---- the start and the end ---- */

/* How to search for the places where a match can start. */
typedef struct LStart {
    BOOL search, end; /* end: it can also start at the end of the string */
    BOOL vector;
    LScan q;
    LSet s;
    uint32_t known;
    int avail;
    BOOL literal; /* look for the literal of the plan too */
    BOOL first;   /* the search is not for the start of the string, which is tried */
} LStart;

static int lj_rank(int v, int mask)
{
    int r;
    if (v >= 256)
        return LRE_RANK_WIDE;
    r = lre_unit_rank[v];
    return mask ? max_int(r, lre_unit_rank[v - 0x20]) : r;
}

/* whether the expression starts with the literal of the plan, in units at known places */
static BOOL lj_starts_with_literal(LC *c, const int *v, const int *mask, int n)
{
    const uint8_t *lit = lre_plan_lit(c->code + get_u32(c->bc + RE_HEADER_BYTECODE_LEN));
    int i, k, len = lit[LRE_LIT_LEN], fold = get_u16(lit + LRE_LIT_FOLD);
    for (i = 0; i + len <= n; i++) {
        for (k = 0; k < len; k++) {
            if (v[i + k] != get_u16(lit + LRE_LIT_UNITS + 2 * k) ||
                (mask[i + k] != 0) != (fold >> k & 1))
                break;
        }
        if (k == len)
            return TRUE;
    }
    return FALSE;
}

/* Whether to look for the literal of the plan before the first attempt. Without a loop an
   attempt costs less than the look. With one it can cost much, which the look saves when the
   literal is not there. */
static BOOL lj_wants_literal(LC *c)
{
    int i;
    if (!(c->code[get_u32(c->bc + RE_HEADER_BYTECODE_LEN)] & LRE_PLAN_LITERAL))
        return FALSE;
    for (i = c->first_op; i < c->nops; i++) {
        if (c->ops[i].flags & (LO_STAR | LO_PLUS | LO_HEAD))
            return TRUE;
    }
    return FALSE;
}

static void lj_start(LC *c, LStart *b)
{
    LSet s[16];
    LFirst f;
    int i, n = 0, v[16], mask[16], a = -1, a2 = -1;

    memset(b, 0, sizeof(*b));
    b->literal = lj_wants_literal(c);
    /* the units at known distances */
    for (i = c->first_op; n < 15 / c->unit; i++) {
        LOp *o = &c->ops[i];
        if (i > c->first_op && (o->flags & LO_LABEL))
            break;
        if (lj_is_unit(o->op) && !(o->flags & LO_STAR)) {
            s[n] = *lj_set(c, i);
            if (s[n].pairs)
                break;
            v[n] = lj_single(&s[n], &mask[n]);
            n++;
            if (o->flags & LO_PLUS)
                break;
        } else if (o->op != REOP_save_start && o->op != REOP_save_end &&
                   o->op != REOP_word_boundary && o->op != REOP_word_boundary_i &&
                   o->op != REOP_not_word_boundary && o->op != REOP_not_word_boundary_i) {
            break;
        }
    }
    for (i = 0; i < n; i++) {
        if (v[i] >= 0 && (a < 0 || lj_rank(v[i], mask[i]) < lj_rank(v[a], mask[a])))
            a = i;
    }
    for (i = 0; i < n && a >= 0; i++) {
        if (i != a && v[i] >= 0 && (a2 < 0 || lj_rank(v[i], mask[i]) < lj_rank(v[a2], mask[a2])))
            a2 = i;
    }
    if (a >= 0) {
        b->search = b->vector = TRUE;
        b->q.kind = SCAN_LITERAL;
        b->q.n = a2 >= 0 ? 2 : 1;
        for (i = 0; i < b->q.n; i++) {
            int k = i ? a2 : a;
            b->q.at[i] = k * c->unit;
            b->q.v[i] = v[k];
            b->q.mask[i] = mask[k];
            b->known |= 1u << k;
        }
        b->q.last = (n - 1) * c->unit;
        b->avail = n;
        if (b->literal && lj_starts_with_literal(c, v, mask, n))
            b->literal = FALSE;
        return;
    }
    if (n > 0) {
        b->s = s[0];
        b->known = 1;
        b->avail = 1;
    } else {
        lj_first(c, c->first_op, &f);
        if (f.any) {
            /* as in ^\s*|\s*$: less can match after the start */
            c->past_start = b->first = TRUE;
            lj_first(c, c->first_op, &f);
            c->past_start = FALSE;
        }
        if (f.any || (c->type == 2 && f.hi))
            return;
        lj_from_first(&b->s, &f);
        b->end = f.end;
    }
    if (lj_count(b->s.bits) >= 240) {
        b->known = 0;
        b->avail = 0;
        b->end = FALSE;
        return;
    }
    b->search = TRUE;
}

/* lj_enter calls the code: it has put the values in JR_RUN, JR_END, JR_START and JR_SLOT and
   the position in RSI, and expects all registers but RBP and RSP to change. */
static void lj_prologue(LC *c)
{
    Jit *j = &c->j;
    e1(j, 0x50 | JR_OFF); /* push, which aligns the stack too */
    e_mov(j, 1, JR_OFF, RSI);
    e_load(j, 1, JR_FLAG, JR_RUN, RUN(flag));
    e_load(j, 1, JR_LIMIT, JR_RUN, RUN(limit));
    e_movp(j, JR_CODE, j->buf);
}

static void lj_epilogue(LC *c)
{
    e1(&c->j, 0x58 | JR_OFF); /* pop */
    e1(&c->j, 0xc3);
}

static void lj_return(LC *c, int value)
{
    e_movi(&c->j, RAX, value);
    lj_jmp(c, L_LEAVE);
}

/* ops before the first one of the expression that only it can fail at, as ^ does */
static BOOL lj_anchored(LC *c)
{
    int i;
    for (i = c->first_op; c->ops[i].op == REOP_save_start; i++)
        ;
    return c->ops[i].op == REOP_line_start;
}

static void lj_cold_code(LC *c)
{
    Jit *j = &c->j;
    int i, k;
    for (i = 0; i < c->ncold && !c->failed; i++) {
        LCold d = c->cold[i];
        if (j->end - j->p < 4096) {
            c->failed = TRUE;
            return;
        }
        lj_bind(c, d.at);
        switch (d.kind) {
        case COLD_SET:
            if (d.s.hi == H_RANGES) {
                for (k = 0; k < d.s.n; k++)
                    lj_in_range(c, d.s.r[2 * k], d.s.r[2 * k + 1], d.yes, NEXT);
            } else {
                e_movp(j, RDI, d.s.op);
                e_mov(j, 0, RSI, RAX);
                e_movi(j, RDX, c->unicode);
                lj_call(c, lj_takes_call);
                e_rr(j, 0, 0, X_TEST, RAX, RAX);
                lj_jcc(c, CC_NE, d.yes);
            }
            lj_jmp(c, d.no);
            break;
        case COLD_WORD:
            /* yes is the register, no the bit */
            k = lj_label(c);
            e_alui(j, 0, X_CMP, RAX, 0x17f);
            lj_jcc(c, CC_E, k);
            e_alui(j, 0, X_CMP, RAX, 0x212a);
            lj_jcc(c, CC_NE, d.back);
            lj_bind(c, k);
            e_movi(j, d.yes, d.no);
            lj_jmp(c, d.back);
            break;
        case COLD_PAIR:
            e_mov(j, 1, RDI, JR_RUN);
            e_movp(j, RSI, d.s.op);
            e_mov(j, 1, RDX, JR_OFF);
            lj_call(c, lj_pair);
            e_rr(j, 0, 1, X_TEST, RAX, RAX);
            lj_jcc(c, CC_G, d.no);
            e_mov(j, 1, JR_OFF, RAX);
            lj_jmp(c, d.back);
            break;
        case COLD_GROW:
            e_mov(j, 1, RDI, JR_RUN);
            e_mov(j, 1, RSI, JR_SP);
            lj_call(c, lj_grow);
            e_rr(j, 0, 1, X_TEST, RAX, RAX);
            lj_jcc(c, CC_E, d.no);
            e_mov(j, 1, JR_SP, RAX);
            e_load(j, 1, JR_SLOT, JR_RUN, RUN(slots));
            lj_jmp(c, d.back);
            break;
        }
    }
}

static void lj_emit(LC *c, LChain *chain)
{
    Jit *j = &c->j;
    LStart b;
    BOOL sticky = (get_u16(c->bc + RE_HEADER_FLAGS) & LRE_FLAG_STICKY) != 0 || lj_anchored(c);
    int i, k, next, search = lj_label(c), attempt = lj_label(c), at_end = lj_label(c);
    int no_memory = lj_label(c), l, base, ways;

    base = (SLOT(c->nslots) + 15) & ~15;
    memset(&b, 0, sizeof(b));
    if (!sticky)
        lj_start(c, &b);
    else
        b.literal = lj_wants_literal(c);
    c->slack = 64;

    lj_prologue(c);
    /* the first entry of the stack: no match here */
    e_stim(j, 0, JR_SLOT, -1, base + 4, 0);
    lj_fix(c, L_ADV, FALSE);
    if (lj_anchored(c)) {
        e_rr(j, 0, 1, X_CMP, JR_OFF, JR_START);
        lj_jcc(c, CC_NE, L_NONE);
    }
    if (b.search && b.first) {
        e_rr(j, 0, 1, X_CMP, JR_OFF, JR_START);
        lj_jcc(c, CC_E, attempt);
        b.known = b.avail = 0;
    }
    lj_bind(c, search);
    if (b.search) {
        if (b.vector)
            lj_scan(c, &b.q, b.end ? at_end : L_NONE);
        else
            lj_find(c, &b.s, b.end ? at_end : L_NONE);
    } else if (!sticky) {
        e_rr(j, 0, 1, X_TEST, JR_OFF, JR_OFF);
        lj_jcc(c, CC_E, at_end);
    }
    lj_bind(c, attempt);
    if (b.literal) {
        l = lj_label(c);
        e_alumi(j, 0, X_CMP, JR_RUN, -1, RUN(literal), 0);
        lj_jcc(c, CC_E, l);
        e_mov(j, 1, RDI, JR_RUN);
        e_mov(j, 1, RSI, JR_OFF);
        lj_call(c, lj_literal);
        e_alui(j, 1, X_CMP, RAX, 1);
        lj_jcc(c, CC_E, L_NONE);
        lj_jcc(c, CC_G, L_TIMEOUT);
        e_rr(j, 0, 1, X_CMP, RAX, JR_OFF);
        if (sticky) {
            lj_jcc(c, CC_NE, L_NONE);
        } else {
            e_mov(j, 1, JR_OFF, RAX);
            lj_jcc(c, CC_NE, search);
        }
        lj_bind(c, l);
    }
    e_mov(j, 1, JR_FROM, JR_OFF);
    e_lea(j, 1, JR_SP, JR_SLOT, base + 8);
    /* the captures have no position */
    if (c->captures > 1) {
        int32_t none[4] = { NOT_SET, NOT_SET, NOT_SET, NOT_SET };
        k = 2;
        if (2 * c->captures - k >= 4) {
            lj_data(c, 0, 0, 0x110, 0, -1, lj_bytes(c, none, 16), 0);
            for (; 2 * c->captures - k >= 4 && j->end - j->p > 4096; k += 4)
                e_movups_store(j, 0, JR_SLOT, -1, SLOT(k));
        }
        for (; k < 2 * c->captures; k++)
            e_stim(j, 0, JR_SLOT, -1, SLOT(k), NOT_SET);
    }

    c->straight = TRUE;
    c->known = b.known;
    c->avail = b.avail;
    for (i = c->first_op; i < c->nops && !c->failed; i = next) {
        LOp *o = &c->ops[i];
        if (j->end - j->p < 8192) {
            c->failed = TRUE;
            break;
        }
        if (!(o->flags & LO_REACH)) {
            next = i + (o->flags & LO_STAR ? 3 : o->flags & LO_PLUS ? 2 :
                        o->flags & LO_CHAIN ? o->x : 1);
            continue;
        }
        /* a label of the first op: the position is JR_OFF there too */
        if (o->flags & LO_LABEL) {
            lj_bind(c, L_BASE + i);
            c->adv = c->avail = c->back = 0;
            c->straight = FALSE;
        }
        if (o->flags & LO_HEAD) {
            lj_poll(c);
            l = lj_label(c);
            e_rr(j, 0, 1, X_CMP, JR_SP, JR_LIMIT);
            lj_jcc(c, CC_A, lj_cold(c, COLD_GROW, NULL, 0, no_memory, l));
            lj_bind(c, l);
        }
        next = lj_op(c, i, chain);
        if (next < c->nops && (o->flags & (LO_STAR | LO_PLUS) || lj_falls(&c->ops[next - 1])) &&
            !(o->flags & LO_CHAIN) && (c->ops[next].flags & LO_LABEL))
            lj_flush(c);
    }

    /* a match: JR_FROM is where it starts */
    lj_bind(c, L_MATCH);
    e_store(j, 0, JR_FROM, JR_SLOT, 0);
    e_movi(j, RAX, 1);
    lj_bind(c, L_LEAVE);
    lj_epilogue(c);

    lj_bind(c, L_POP);
    e_alui(j, 1, X_SUB, JR_SP, 8);
    e_load(j, 0, RAX, JR_SP, 4);
    e_rm(j, 0, 1, 0x63, JR_OFF, JR_SP, 0);
    e_rr(j, 0, 1, X_ADD, RAX, JR_CODE);
    e1(j, 0xff);
    e1(j, 0xe0);

    /* no match here */
    lj_bind(c, L_ADV);
    if (!sticky) {
        lj_poll(c);
        e_mov(j, 1, JR_OFF, JR_FROM);
        e_rr(j, 0, 1, X_TEST, JR_OFF, JR_OFF);
        lj_jcc(c, CC_E, L_NONE);
        if (c->type == 2 && !b.search) {
            /* over a pair */
            lj_unit_load(c, RAX, 0);
            e_alui(j, 1, X_ADD, JR_OFF, 2);
            e_alui(j, 0, X_AND, RAX, 0xfc00);
            e_alui(j, 0, X_CMP, RAX, 0xd800);
            lj_jcc(c, CC_NE, search);
            e_rr(j, 0, 1, X_TEST, JR_OFF, JR_OFF);
            lj_jcc(c, CC_E, search);
            lj_unit_load(c, RAX, 0);
            e_alui(j, 0, X_AND, RAX, 0xfc00);
            e_alui(j, 0, X_CMP, RAX, 0xdc00);
            lj_jcc(c, CC_NE, search);
            e_alui(j, 1, X_ADD, JR_OFF, 2);
        } else {
            e_alui(j, 1, X_ADD, JR_OFF, c->unit);
        }
        lj_jmp(c, search);
        lj_bind(c, at_end);
        e_movi(j, JR_OFF, 0);
        e_alumi(j, 0, X_CMP, JR_RUN, -1, RUN(inside), 0);
        lj_jcc(c, CC_E, attempt);
    }
    lj_bind(c, L_NONE);
    lj_return(c, 0);
    lj_bind(c, L_TIMEOUT);
    lj_return(c, LRE_RET_TIMEOUT);
    lj_bind(c, no_memory);
    lj_return(c, LRE_RET_MEMORY_ERROR);

    lj_cold_code(c);

    /* the entries with old values of slots */
    lj_bind(c, L_UNDO);
    for (i = 0; i < c->nslots && !c->failed; i++) {
        if (j->end - j->p < 64) {
            c->failed = TRUE;
            return;
        }
        lj_bind(c, L_BASE + c->nops + i);
        e_store(j, 0, JR_OFF, JR_SLOT, SLOT(i));
        lj_jmp(c, L_POP);
    }
    lj_bind(c, L_UNDO_END);
    /* the entries of chains */
    ways = L_BASE + c->nops + c->nslots;
    for (i = c->first_op; i < c->nops && !c->failed; i++) {
        LOp *o = &c->ops[i];
        if (!(o->flags & LO_CHAIN) || !(o->flags & LO_REACH))
            continue;
        for (k = 0; k <= o->x; k++) {
            next = k == 0 ? i + o->x : c->ops[i + o->x - k].target;
            if (c->labels[ways + next] >= 0)
                continue;
            if (j->end - j->p < 64) {
                c->failed = TRUE;
                return;
            }
            lj_bind(c, ways + next);
            lj_poll(c);
            lj_jmp(c, L_BASE + next);
        }
    }

    /* data */
    while ((uintptr_t)j->p & 15)
        e1(j, 0xcc);
    if (j->end - j->p < c->ndata + ((c->ntab + 7) >> 3) * 256) {
        c->failed = TRUE;
        return;
    }
    for (i = 0; i < c->ndata; i += 16) {
        if (c->data_label[i >> 4])
            lj_bind(c, c->data_label[i >> 4]);
        memcpy(j->p, c->data + i, 16);
        j->p += 16;
    }
    lj_bind(c, c->tab_label);
    for (i = 0; i < c->ntab; i += 8) {
        int u;
        for (u = 0; u < 256; u++) {
            uint8_t v = 0;
            for (k = 0; k < 8 && i + k < c->ntab; k++)
                v |= BIT(c->tabs[i + k].bits, u) << k;
            e1(j, v);
        }
    }
}

/* compiles the expression bc for strings of a type. FALSE when there is no memory. */
static BOOL lj_compile(LreJit *lj, LreCode *code, const uint8_t *bc, int type, void *opaque)
{
    LC c_s, *c = &c_s;
    LChain *chain;
    int i, flags = get_u16(bc + RE_HEADER_FLAGS);
    BOOL full = FALSE;

    memset(c, 0, sizeof(*c));
    c->lj = lj;
    c->opaque = opaque;
    c->bc = bc;
    c->code = bc + RE_HEADER_LEN;
    c->type = type;
    c->unit = type ? 2 : 1;
    c->unicode = (flags & (LRE_FLAG_UNICODE | LRE_FLAG_UNICODE_SETS)) != 0;
    c->captures = lre_capture_count(bc);
    c->nreg = bc[RE_HEADER_REGISTER_COUNT];
    c->nslots = 2 * c->captures + c->nreg;
    code->never = TRUE;
    if (c->nslots > LRE_JIT_SLOTS || (!(flags & LRE_FLAG_STICKY) && !lre_has_loop(bc)))
        return TRUE;
    chain = lre_realloc(opaque, NULL, sizeof(*chain));
    if (!chain) {
        code->never = FALSE;
        return FALSE;
    }
    c->j.buf = c->j.p = (uint8_t *)(((uintptr_t)lj->p + 15) & ~(uintptr_t)15);
    c->j.end = lj->end;
    if (!lj_decode(c) || c->nslots > LRE_JIT_SLOTS)
        goto done;
    c->first_op = flags & LRE_FLAG_STICKY ? 0 : 3; /* after the loop over the positions */
    for (i = 0; i < L_BASE + 2 * c->nops + c->nslots && !c->failed; i++)
        lj_label(c);
    c->tab_label = lj_label(c);
    if (c->failed || !lj_analyze(c, chain) || c->failed)
        goto done;
    lj_emit(c, chain);
    if (c->failed || c->slack > LRE_JIT_SLACK)
        goto done;
    for (i = 0; i < c->nfix; i++) {
        LFix *x = &c->fix[i];
        int32_t v = c->labels[x->label];
        if (v < 0) {
#ifdef JIT_STATS
            abort();
#endif
            goto done;
        }
        if (x->rel)
            v -= x->site + 4;
        else
            v += get_u32(c->j.buf + x->site);
        put_u32(c->j.buf + x->site, v);
    }
    code->entry = c->j.buf - lj->buf;
    code->slack = c->slack;
    code->nslots = c->nslots;
    code->never = FALSE;
    lj->p = c->j.p;
done:
    /* when the buffer was almost empty, more room does not help */
    if (c->failed && !code->entry) {
        full = lj->p - lj->buf > LRE_JIT_BYTES / 4;
        code->never = !full;
    }
    lre_realloc(opaque, chain, 0);
    lre_realloc(opaque, c->ops, 0);
    lre_realloc(opaque, c->seen, 0);
    lre_realloc(opaque, c->sets, 0);
    lre_realloc(opaque, c->todo, 0);
    lre_realloc(opaque, c->labels, 0);
    lre_realloc(opaque, c->fix, 0);
    lre_realloc(opaque, c->cold, 0);
    lre_realloc(opaque, c->data, 0);
    lre_realloc(opaque, c->data_label, 0);
    lre_realloc(opaque, c->tabs, 0);
    return !full;
}

/* ---- the table of the compiled expressions ---- */

static uint32_t lj_hash(const uint8_t *bc)
{
    return ((uint32_t)(uintptr_t)bc >> 4) * 0x9e3779b1u >> 12;
}

static LreEntry *lj_lookup(LreJit *lj, const uint8_t *bc)
{
    uint32_t i;
    LreEntry *e;
    for (i = lj_hash(bc);; i++) {
        e = &lj->table[i & (lj->size - 1)];
        if (e->bc == bc || !e->bc)
            return e;
    }
}

/* forgets all machine code */
static void lj_reset(LreJit *lj, void *opaque)
{
    uint32_t i;
    for (i = 0; i < lj->size; i++) {
        if (lj->table[i].bc)
            lre_code_ref(opaque, lj->table[i].bc, -1);
    }
    memset(lj->table, 0, sizeof(lj->table[0]) * lj->size);
    lj->count = 0;
    lj->p = lj->buf + 16;
    lj_not_ready(lj, NULL);
}

/* the entry of an expression that has none yet, or NULL */
static LreEntry *lj_add(LreJit *lj, const uint8_t *bc, void *opaque)
{
    LreEntry *e, *old = lj->table;
    uint32_t i, n = lj->size;
    if (lj->count >= 1 << 13)
        lj_reset(lj, opaque);
    if (2 * lj->count >= n) {
        lj->table = lre_realloc(opaque, NULL, sizeof(*e) * (n ? 2 * n : 32));
        if (!lj->table) {
            lj->table = old;
            return NULL;
        }
        lj->size = n ? 2 * n : 32;
        memset(lj->table, 0, sizeof(*e) * lj->size);
        for (i = 0; i < n; i++) {
            if (old[i].bc)
                *lj_lookup(lj, old[i].bc) = old[i];
        }
        lre_realloc(opaque, old, 0);
    }
    e = lj_lookup(lj, bc);
    e->bc = bc;
    lre_code_ref(opaque, bc, 1);
    lj->count++;
    return e;
}

static LreJit *lj_make(void *opaque)
{
    LreJit *lj = lre_realloc(opaque, NULL, sizeof(*lj));
    int i;
    if (!lj)
        return NULL;
    memset(lj, 0, sizeof(*lj));
    for (i = 0; i < LRE_JIT_READY; i++) {
        lj->run[i].lj = lj;
        lj->run[i].flag = lre_interrupt_flag(opaque);
    }
    return lj;
}

/* the machine code of an expression for strings of a type, or NULL: n units are to be read */
static no_inline LreCode *lj_get_slow(LreJit **plj, LreEntry *e, const uint8_t *bc, int type,
                                      int n, void *opaque)
{
    LreJit *lj = *plj;
    LreCode *code;
    uint32_t h;

    if (!lj) {
        lj = *plj = lj_make(opaque);
        if (!lj)
            return NULL;
    }
    if (!e) {
        h = lj_hash(bc) & (LRE_JIT_HEAT - 1);
        if (lj->heat[h].bc != bc) {
            lj->heat[h].bc = bc;
            lj->heat[h].heat = 0;
        }
        lj->heat[h].heat += 1 + (n >> 8);
        if (LRE_JIT_RUNS && lj->heat[h].heat < LRE_JIT_RUNS + get_u32(bc + RE_HEADER_BYTECODE_LEN) / 2)
            return NULL;
        lj->heat[h].heat = 0;
        if (!lj->buf) {
            lj->buf = (uint8_t *)(uintptr_t)host(HOST_CODE_MEMORY, LRE_JIT_BYTES, 0, 0, 0);
            if (!lj->buf) {
                /* not asked again */
                lj->buf = lj->end = (uint8_t *)16;
            } else {
                lj->end = lj->buf + LRE_JIT_BYTES;
            }
            lj->p = lj->buf + 16;
        }
        if (lj->end == lj->buf)
            return NULL;
        e = lj_add(lj, bc, opaque);
        if (!e)
            return NULL;
    }
    code = &e->code[type];
    if (code->never)
        return NULL;
    if (!lj_compile(lj, code, bc, type, opaque)) {
        /* No room: all starts again with an empty buffer. */
        if (lj->p - lj->buf > LRE_JIT_BYTES / 4)
            lj_reset(lj, opaque);
        return NULL;
    }
    return code->never ? NULL : code;
}

static force_inline LreCode *lj_get(LreJit **plj, const uint8_t *bc, int type, int n,
                                    void *opaque)
{
    LreJit *lj = *plj;
    LreEntry *e = NULL;
    if (lj && lj->size) {
        e = lj_lookup(lj, bc);
        if (e->bc) {
            if (e->code[type].entry)
                return &e->code[type];
            if (e->code[type].never)
                return NULL;
        } else {
            e = NULL;
        }
    }
    return lj_get_slow(plj, e, bc, type, n, opaque);
}

/* frees what is not in the memory of the code */
void lre_jit_free(void *state, void *opaque, void (*free_memory)(void *, void *),
                  void (*free_code)(void *, const uint8_t *))
{
    LreJit *lj = state;
    uint32_t i;
    if (!lj)
        return;
    for (i = 0; i < lj->size; i++) {
        if (lj->table[i].bc)
            free_code(opaque, lj->table[i].bc);
    }
    free_memory(opaque, lj->table);
    free_memory(opaque, lj->stack);
    free_memory(opaque, lj);
}

static force_inline LreRun *lj_slot(LreJit *lj, const uint8_t *bc, int cbuf_type)
{
    uintptr_t h = (uintptr_t)bc;
    return &lj->run[((h >> 4) ^ (h >> 9) ^ cbuf_type) % LRE_JIT_READY];
}

/* the run of bc, ready, or NULL when the interpreter has to run it */
static no_inline LreRun *lj_ready(const uint8_t *bc, int cbuf_type, int n, void *opaque)
{
    LreJit **plj = (LreJit **)lre_jit_state(opaque), *lj;
    LreCode *code;
    LreRun *r;
    size_t need;
    BOOL unicode = (get_u16(bc + RE_HEADER_FLAGS) & (LRE_FLAG_UNICODE | LRE_FLAG_UNICODE_SETS)) != 0;
    int type = cbuf_type == 1 && unicode ? 2 : cbuf_type;

    code = lj_get(plj, bc, type, n, opaque);
    if (!code)
        return NULL;
    lj = *plj;
    need = code->nslots * 4 + 2 * (size_t)code->slack + 64;
    if (unlikely(lj->stack_size < need)) {
        uint8_t *p;
        need = need < LRE_JIT_STACK ? LRE_JIT_STACK : need;
        p = lre_realloc(opaque, lj->stack, need);
        if (!p)
            return NULL;
        lj->stack = p;
        lj->stack_size = need;
        lj_not_ready(lj, NULL);
    }
    r = lj_slot(lj, bc, cbuf_type);
    r->bc = bc;
    r->cbuf_type = cbuf_type;
    r->type = type;
    r->unicode = unicode;
    r->slots = (int32_t *)lj->stack;
    r->slack = code->slack;
    r->limit = lj->stack + lj->stack_size - code->slack;
    r->entry = lj->buf + code->entry;
    return r;
}

/* runs r->entry from off */
static force_inline int lj_enter(LreRun *r, int64_t off)
{
    register LreRun *run __asm__("r15") = r;
    register const uint8_t *end __asm__("r13") = r->end;
    register int32_t *slots __asm__("r14") = r->slots;
    register int64_t start __asm__("r9") = r->start;
    int ret;
    __asm__ volatile("call *%c[entry](%%r15)"
                     : "=a"(ret), "+S"(off), "+r"(run), "+r"(end), "+r"(slots), "+r"(start)
                     : [entry] "i"(offsetof(LreRun, entry))
                     : "rbx", "rcx", "rdx", "rdi", "r8", "r10", "r11", "r12", "xmm0", "xmm1", "xmm2",
                       "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11",
                       "xmm12", "xmm13", "xmm14", "xmm15", "cc", "memory");
    return ret;
}

/* Runs machine code when there is some. The result is as the one of lre_exec, and *pslots has
   the captures: offsets from the end of the string in bytes, NOT_SET for none. They are there
   until the next run. LRE_JIT_NONE: the interpreter has to do it. */
#define LRE_JIT_NONE (-3)
static force_inline int lj_exec(int32_t **pslots, const uint8_t *bc, const uint8_t *cbuf,
                                int cindex, int clen, int cbuf_type, BOOL inside, void **state, void *opaque)
{
    LreJit *lj = *state;
    LreRun *r = NULL;
    int64_t off;
    int ret;

    if (likely(lj != NULL))
        r = lj_slot(lj, bc, cbuf_type);
    if (unlikely(!lj || r->bc != bc || r->cbuf_type != cbuf_type)) {
        r = lj_ready(bc, cbuf_type, clen - cindex, opaque);
        if (!r)
            return LRE_JIT_NONE;
    }
    off = (int64_t)(cindex - clen) * (1 << cbuf_type);
    r->end = cbuf + ((size_t)clen << cbuf_type);
    r->start = -((int64_t)clen << cbuf_type);
    r->literal = 1;
    r->inside = inside;
    r->opaque = opaque;
    if (r->type == 2 && 0 < cindex && cindex < clen) {
        const uint16_t *p = (const uint16_t *)(r->end + off);
        if (is_lo_surrogate(*p) && is_hi_surrogate(p[-1]))
            off -= 2;
    }
    ret = lj_enter(r, off);
    *pslots = r->slots;
    return ret;
}

/* lj_done that keeps the slots, which are at the start of the stack: they are returned */
static force_inline int32_t *lj_done_keep(int32_t *slots, LreJit *lj, void *opaque)
{
    _Static_assert(LRE_JIT_SLOTS * 4 <= LRE_JIT_KEEP, "the slots are in what is kept");
    if (unlikely(lj->stack_size > LRE_JIT_KEEP)) {
        uint8_t *p = lre_realloc(opaque, lj->stack, LRE_JIT_KEEP);
        if (p) {
            lj->stack = p;
            lj->stack_size = LRE_JIT_KEEP;
            lj_not_ready(lj, NULL);
            slots = (int32_t *)p;
        }
    }
    return slots;
}

/* the memory of a run that went deep is given back */
static force_inline void lj_done(void *opaque)
{
    LreJit *lj = *(LreJit **)lre_jit_state(opaque);
    if (unlikely(lj->stack_size > LRE_JIT_KEEP)) {
        lre_realloc(opaque, lj->stack, 0);
        lj->stack = NULL;
        lj->stack_size = 0;
        lj_not_ready(lj, NULL);
    }
}

/* lre_exec and lre_exec_inside with machine code */
static int lj_run(uint8_t **capture, const uint8_t *bc, const uint8_t *cbuf, int cindex,
                  int clen, int cbuf_type, BOOL inside, void *opaque)
{
    const uint8_t *end = cbuf + ((size_t)clen << cbuf_type);
    int32_t *slots;
    int i, n, ret = lj_exec(&slots, bc, cbuf, cindex, clen, cbuf_type, inside,
                            lre_jit_state(opaque), opaque);
    if (ret == LRE_JIT_NONE)
        return ret;
    if (ret == 1) {
        n = 2 * lre_capture_count(bc);
        for (i = 0; i < n; i++)
            capture[i] = slots[i] == NOT_SET ? NULL : (uint8_t *)end + slots[i];
    }
    lj_done(opaque);
    return ret;
}

/* qjs: the JIT of the register loop. It compiles hot code of the register machine to machine
   code while the code runs: a piece is compiled when it is reached for the first time, with the
   types that its values have then ("lazy basic block versioning"). What was assumed is checked
   by the code, and a check that fails reaches a stub, which compiles the piece again for the
   types it finds. Types and registers that are known at the end of a loop are so known at its
   start as well, without a separate analysis.

   Machine code uses the frames of the register loop, and it can leave at the start of each
   instruction: it stores its registers in the frame, and the loop goes on. So only the
   instructions that matter are compiled, and all rare cases stay in the loop or its helpers.

   A place where the loop enters machine code has the opcode RV_JIT in the code of the function.
   JFunc.ops has the original code.

   Nothing here depends on memory: when there is none, what is compiled is thrown away and the loop
   goes on (jit_give_up). When the memory for code is full, or when the JIT keeps too much alive,
   all machine code is thrown away as soon as none runs, and it starts again (jit_reset). */

typedef struct Jit Jit;

/* T_CATCH: the catch offset of the record of a pattern, where the compiler knows the index (jit_vdstart) */
enum { T_UNK, T_INT, T_F64, T_BOOL, T_CATCH, T_NULL, T_UNDEF, T_OBJ, T_STR };
static const int8_t jt_tag[9] = { 0, JS_TAG_INT, JS_TAG_FLOAT64, JS_TAG_BOOL, JS_TAG_CATCH_OFFSET, JS_TAG_NULL,
                                  JS_TAG_UNDEFINED, JS_TAG_OBJECT, JS_TAG_STRING };
#define T_IS_REF(t) ((t) == T_UNK || (t) >= T_OBJ)
#define T_IS_NUM(t) ((t) == T_INT || (t) == T_F64)

/* where a value is: in its slot of the frame, in a register, nowhere because it is a constant, or
   in the slot x of a local, for a temp that is a copy of it */
/* K_VIRT and K_HEAD: an object that is not made, see regvm-jit-virtual.h */
enum { K_MEM, K_REG, K_IMM, K_ALIAS, K_VIRT, K_HEAD };
#define JF_DIRTY 1 /* the slot of the frame does not have the value yet */
#define JF_OWED 2  /* the value has no reference of its own, something else keeps it alive */
#define JF_TAG 4   /* the slot of the frame has the right tag */
#define JF_ARR 8   /* an object of the class Array. Of a string: one of JSRuntime.chars. */
#define JF_FUN 16  /* the function of the frame, slot 0: x is which object. In the slot of the header: x
                      is the number of arguments. */
#define JF_LENT 32 /* a parameter, this or func: the frame of the caller or a pin of the JIT has the
                      reference, as long as this frame runs. It gets one of its own when machine code
                      is left (jit_unlend, jit_left). */
#define JF_HELD (JF_OWED | JF_LENT)
#define JIT_OBJECTS 1000 /* checks of which object it is, in a function */

/* what is known of a slot. All zero: it is in the frame, nothing is known. */
typedef struct JV {
    uint32_t type : 4, kind : 3, reg : 5, flags : 6;
    uint32_t slot : 10; /* in a JSnap: which one it is */
    uint32_t none : 4;
    uint32_t x; /* the id of the shape of an object, the payload of K_IMM, the slot of K_ALIAS */
    uint32_t n; /* the number of the value, or 0: regvm-jit-facts.h */
} JV;

/* the state of all slots: what is not in e is as in base, and without base all zero */
typedef struct JSnap {
    const struct JSnap *base;
    int n;
    JV e[0];
} JSnap;

typedef struct JVer {
    struct JVer *next;
    struct JVer *made; /* the one before it in the same compilation */
    struct JFunc *f;
    uint32_t pc, addr;
    JSnap *s;
} JVer;

typedef struct JFunc {
    struct JFunc *next;
    RVFunc *rf;
    uint8_t *ops;
    uint32_t *gen;  /* the machine code for each pc where nothing is known, 0 none */
    uint8_t *seen;  /* what was compiled before it was hot */
    struct OInfo *opt; /* regvm-opt.h */
    uint8_t *made;  /* how often each pc was compiled, at most JIT_COPIES */
    uint8_t *marks; /* a bit for each pc that got the opcode RV_JIT */
    size_t size;
    JVer **ver;     /* the versions of each pc, in the list pc % nver */
    uint32_t nver;
    int epochs, objects;
    int32_t left;   /* runs and rounds until it is hot */
    BOOL hot;       /* functions are compiled into it: see jit_hot */
    BOOL any;       /* RVFunc.any was made, or can not be */
    /* A function as a part of the code of a caller is a JFunc of its own, see regvm-jit-inline.h: up is
       the JFunc of the caller, and the rest is for the call. All other JFuncs have up NULL. */
    struct JFunc *up, *kids, *sib;
    uint32_t end;   /* where the caller goes on */
    int win;        /* the slot of the function in the window of the call in Jit.v */
    int lo;         /* the first slot of its frame: the same, or after the arguments when it reads them and
                       there are more than it has parameters (jit_shift) */
    int argc;
    int res;        /* the slot of the result, or -1 */
    int dst;        /* RVHeader.dst */
    int level;      /* how many callers */
    int limit;      /* there is room on the stack up to this slot, 0: not checked */
    int inlined;    /* the size of all that is in this one, for the JFunc without up */
#ifdef JIT_STATS
    int no, off;
#endif
} JFunc;

typedef struct JKnown { const JFunc *f; const JSObject *p; } JKnown;

#define JSITES 8
enum { S_NEXT, S_RET, S_RET_DROP, C_EXIT, C_EXC, C_FREE, C_CALL, C_POLL, C_LEAF };
typedef struct JCold {
    uint8_t kind, depth, nsite;
    int8_t reg, tagreg; /* C_FREE */
    int8_t tag;
    uint16_t live_x;
    uint16_t live_g;
    uint32_t site[JSITES];
    uint32_t pc, end, back;
    int d, w, argc, mode;
    uint32_t gen;
    const void *fn; /* C_LEAF: jit_cold_leaf */
    uint64_t k;
    JFunc *f;
    JSnap *s;
} JCold;

typedef struct JStub {
    JFunc *f;
    const JSnap *s;
    uint32_t *site;
    uint32_t pc, addr, at;
    int d;
    uint8_t kind, depth, nsite;
    uint8_t inside; /* its state is the one after the start of a version */
    uint8_t tries;  /* compilations that were given up */
    uint8_t count;  /* the function is hot when this is reached */
    uint8_t leave;  /* machine code is left here, 1 more than why: with objects that are not made */
    const struct OExit *opt; /* of the second tier: why it is reached */
} JStub;

/* The memory for code comes in blocks, so that a system which counts all memory that can be used
   counts little. Addresses in code are offsets from the first block. */
#define JIT_BLOCK (1u << 20)
#define JIT_BLOCKS 32
#define JIT_TAGS 12
/* A block starts with the code that mostly runs. From here on it has the ways that are rarely taken:
   stubs, exits and frees. That is nearly half of the code, and the processor reads the rest faster
   without it. Both are in one block because a jump with a condition of arm64 does not go further. */
#define JIT_BLOCK_COLD (544u << 10)
/* what must be free in both parts to start a compilation, and for one instruction or jump in it */
#define JIT_ROOM (96u << 10)
#define JIT_ROOM_OP (32u << 10)
/* what the JIT knows of the code. It is not part of the memory limit of the runtime. */
#ifndef JIT_DATA
#define JIT_DATA (48u << 20)
#endif
#define JIT_COLD 600
#define JIT_SCRATCH (256u << 10)
#define JIT_PINS 64 /* more than one instruction needs */
#define JIT_TRIES 3
#ifndef JIT_VERSIONS
#define JIT_VERSIONS 5
#endif
/* A pc that was compiled so often is a label from then on: the ways that different kinds of values make
   meet there again. Without it a row of checks has a copy of the rest for each way through it. */
#define JIT_COPIES 16
/* and in a function that is not hot: most code of a large program, which has to fit into the caches */
#ifndef JIT_VERSIONS_COOL
#define JIT_VERSIONS_COOL 2
#endif
#ifndef JIT_COPIES_COOL
#define JIT_COPIES_COOL 3
#endif
/* arguments, locals and temps of a function that gets machine code */
#define JIT_SLOTS 512
/* and of the objects that are not made: in Jit.v after those, see regvm-jit-virtual.h */
#define JIT_VSLOTS 128
#define JIT_ALL (JIT_SLOTS + JIT_VSLOTS)
#define JFACTS 16 /* fields that are known at a time: in Jit.v after the objects */
#define FACT_EPOCH (JIT_ALL + 2 * JFACTS) /* its type is not 0: Jit.epoch_ok */
#define JIT_ALL_SLOTS (FACT_EPOCH + 1)
#ifndef JIT_DEPTH
#define JIT_DEPTH 4
#endif
#ifndef JIT_LEVELS
#define JIT_LEVELS 8 /* inlined functions in each other */
#endif

/* A call in machine code does not write the header of the frame. It pushes the number of its JSite,
   and jit_headers writes the headers of all frames of the run before anything reads them: when a
   helper is called and when machine code is left. A number below 0: the header is written. Few C functions look at
   the frames, so the helpers that call one leave it to jit_late. */
#define JSITE_COPIES 6
typedef struct JSite {
    RVFunc *rf;           /* of the callee */
    const uint8_t *retpc; /* where the caller goes on */
    int hb;               /* from F of the caller to F of the callee, 0 when it is not known here */
    int dst;
    int argc;             /* or -1 when the code has written it, with rf and dst, or nothing reads it */
    int ncopy;
    uint64_t lent;        /* the slots of the caller that are JF_LENT, by their number */
    struct { int16_t to, from; } copy[JSITE_COPIES]; /* its parameters that are K_ALIAS: slots from its F on */
} JSite;
#define JSITE_DONE (-1 - (int64_t)INT32_MAX)

/* Where an object whose shape has this find_id, and its prototypes, have the property atom: for places that see
   objects of many kinds. With JIT_FIND_OWN as the epoch it is its own property x. Else the one of a
   prototype at the address x, or none when x is 0, as long as the epoch is the same. */
typedef struct JFind {
    uint32_t id, atom, epoch, x;
} JFind;
#define JIT_FINDS 4096
#define JIT_FIND_OWN UINT32_MAX
/* its own, and one that can be written: for jit_mega */
#define JIT_FIND_PUT (UINT32_MAX - 1)
/* where the table has it. Machine code knows how this is done. */
#define JIT_FIND_AT(id, atom) (((id) + (uint32_t)(atom) * 17) % JIT_FINDS)

/* what an object is that is not made */
typedef struct JVKind {
    uint8_t type;
    uint8_t n;       /* its fields */
    uint16_t room;   /* for how many properties there is to be room in its block */
    JSShape *sh;
} JVKind;
#define JIT_VKINDS 1024

struct Jit {
    JSValue *F;      /* the frame when machine code is left */
    int why;
    JSRuntime *rt;
    JSContext *ctx;  /* of the function that is compiled */
    uint8_t *buf, *p, *end;
    uint8_t *cold_p, *cold_end; /* the same for the part of the block that is rarely used */
    uint8_t *block[JIT_BLOCKS];
    uint32_t used;   /* of the first block, by what is never thrown away */
    int nblock, in;  /* the blocks there are, and the one with p */
    int nuse;        /* how many of them have code */
    /* The code of functions that are hot has blocks of its own in a large program, so that the processor finds it
       close together. side: whether p is in one of them. The other place where code goes on: */
    BOOL side;
    struct { int in; uint8_t *p, *end, *cold_p, *cold_end; } other;
    int running;     /* runs of machine code that have not ended */
    uint8_t failed;  /* the compilation in progress is thrown away */
    uint8_t chars;   /* JSRuntime.chars has all strings */
    uint8_t full;    /* start again when no machine code runs */
    uint8_t grown;   /* a full collection is due: jit_collect */
    uint32_t collected; /* how often */
    size_t gone;     /* the bytes of functions that only machine code still has */
    size_t data;
    /* the word of an object with the bits of its kind, and the masks of some */
    struct { int at; uint32_t exotic, extensible, proto, fast_array, std_proto; } layout;
    const uint8_t *(*enter)(JSRuntime *, JSStackFrame *, JSValue *, void *);
    JSAtom tags[JIT_TAGS]; /* the strings of jl_to_tag that were used */
    uint32_t t_stub, t_exit[5], t_return, t_frame, t_help, t_late, t_call, t_quick[5], t_free;
    uint64_t rsp;    /* the machine stack of the run in progress */
    uint64_t top;    /* what it would be, and 8 less, without the frames of call_depth */
    const uint8_t *at; /* where the loop goes on */
    /* A call of a C function in progress, in the frame F with the machine stack at sp, whose headers are not
       written: jit_late. F is NULL when there is none. */
    struct { JSValue *F; int64_t *sp; } late;
    JSite *sites;
    int nsite, csite;
    JSValue ret;     /* of JIT_RETURN */
    JSValue *frame;  /* that the code is compiled for, NULL in a function it calls */
    JFunc *funcs;
    JStub *stubs;
    int nstub, cstub;
    uint8_t *arena;
    size_t arena_left;
    void *chunks;
    /* references that machine code needs: shapes, objects and functions it compares with */
    JSValue *pins;
    int npin, cpin;
    struct JHosted *hosted; /* regvm-jit-hosted.h */
    int nhosted, chosted;
    /* the compilation in progress */
    JFunc *f;
    JSObject *func;                 /* the function of f now, and those of its callers by their level */
    JSObject *funcs_of[JIT_LEVELS + 1];
    const uint64_t *save;
    /* v has the slots of the frame F from base on, and of its arguments and locals from lo on. Under them
       are those of the callers, when the function is a part of their code. */
    int lo, base, total, depth, done;
    uint32_t pc, change;
    BOOL inside;     /* the next instruction needs no version, although it is a label */
    JV v[JIT_ALL_SLOTS];
    JSValue hint[JIT_ALL];
    uint8_t hinted[JIT_ALL];
    int nv;          /* slots in use from JIT_SLOTS on */
    BOOL vmade;      /* this instruction has made one of these objects */
    int passed;      /* ticks in a row at places that have machine code */
    int nvkind, nvkind0, nvleft; /* nvkind0: before the compilation in progress */
    JSValue vleft[JIT_VSLOTS]; /* jit_vleave */
    uint16_t gmap[16], xmap[16];
    /* the facts, which are in v from JIT_ALL on */
    uint16_t fmap[2][16];
    JSValue fhint[JFACTS];
    uint8_t fhinted[JFACTS];
    int fact_next;
    BOOL facts;
    uint32_t numbers;
    uint32_t pin, xpin, clock, guse[16], xuse[16];
    const JSString *kstr[16]; /* the constant that a register has, when it is known: see jit_constant_of */
    JVer *made;
    BOOL now;        /* the code for this instruction runs next: the heap is as the code will find it */
    uint32_t call, called; /* the last e_call_over, or 0, and its e_called */
    int ncold;
    uint32_t hold;   /* a register that no slot has: low_r */
    /* h * 31 + c | 0: the double in slot low - 1, a whole number that is not larger than low_max, has
       its low 32 bits in the register low_r too, which hold keeps (jit_low). 0: none. */
    int low, low_r;
    double low_max;
    JSObject *parked; /* for the next jit_enter: the built-in apply, for the slot parked_at */
    int parked_at;
    BOOL merge;      /* other ways reach the next instruction too */
    int virt;        /* for jit_left: frames without an entry on the machine stack */
    uint64_t *dbl;   /* the doubles of K_IMM */
    int ndbl, cdbl;
    JKnown known[256]; /* jit_known */
    JFind finds[JIT_FINDS]; /* jit_find */
    JVKind vkind[JIT_VKINDS];
    uint8_t ofb[4096];   /* opt_fb */
    struct OLoop *onew;  /* made by this compilation */
    uint32_t *ogen;      /* JFunc.gen that it has set */
    uint32_t many[2048]; /* a bit for each instruction that saw more than JIT_DEPTH kinds: jit_guesses */
#ifdef JIT_STATS
    uint32_t helped[256], called_by[256], inlined, left[256], stubbed[256], frees[256], entered, gave_up, resets, largest;
    size_t used_by[4]; /* bytes of all: states of stubs, of versions, functions, and resets for the heap */
#endif
    /* not set to zero by jit_make */
    JCold cold[JIT_COLD];
    /* the states of cold, which most need only until the end of the compilation: see jit_keep */
    size_t nscratch;
    const JSnap *kept, *kept_of, *kept_full;
    uint64_t scratch[JIT_SCRATCH / 8];
    /* for jit_alloc when there is no memory: as large as a JSnap with all slots, or a JVer */
    uint64_t spare[(sizeof(JSnap) + JIT_ALL_SLOTS * sizeof(JV)) / 8 + 1];
};
#define jit_layout (j->layout)
#define JIT_AT(j, addr) ((j)->buf + (int32_t)(addr))

/* why machine code is left: for the instruction at pc, for the host, for an exception, with the
   value that the frame F returns, and for the frame F that was just made */
enum { JIT_NEXT, JIT_POLL, JIT_EXC, JIT_RETURN, JIT_FRAME };

/* The piece that is compiled is thrown away at its next step. Until then the code that is made has
   no meaning, but everything must go on. */
static void jit_give_up(Jit *j) { j->failed = TRUE; }
/* the same for what should never happen */
#ifdef JIT_STATS
#define JIT_BUG(j) abort()
#else
#define JIT_BUG(j) jit_give_up(j)
#endif

/* JIT_FAULTS is for tests: one of so many requests for memory fails. */
#ifdef JIT_FAULTS
static uint32_t jit_requests = 1;
static BOOL jit_fault(void)
{
    jit_requests = jit_requests * 1103515245 + 12345;
    return (jit_requests >> 16) % JIT_FAULTS == 0;
}
#else
#define jit_fault() FALSE
#endif

/* The memory of the JIT. p had the size old. */
static void *jit_realloc(Jit *j, void *p, size_t old, size_t size)
{
    if (j->data - old + size > JIT_DATA) {
        j->full = TRUE;
        return NULL;
    }
    p = jit_fault() ? NULL : __builtin_realloc(p, size);
    if (p)
        j->data += size - old;
    return p;
}
static void jit_mfree(Jit *j, void *p, size_t size)
{
    j->data -= size;
    __builtin_free(p);
}

/* the helpers that have something to try first, see jq_getf, and where machine code calls fn */
static int jq_getf(JSContext *ctx, JSValue *F, const uint8_t *ip, int temp, uint32_t k);
static int jq_putf(JSContext *ctx, JSValue *F, const uint8_t *ip, int unused, uint32_t k);
static int jq_getel(JSContext *ctx, JSValue *F, const uint8_t *ip, int mode, uint32_t k);
static int jh_getf(JSContext *ctx, JSValue *F, const uint8_t *ip, int temp);
static int jh_putf(JSContext *ctx, JSValue *F, const uint8_t *ip);
static int jh_getel(JSContext *ctx, JSValue *F, const uint8_t *ip, int mode);
static int jq_instof(JSContext *ctx, JSValue *F, const uint8_t *ip, int unused, uint32_t k);
static int jh_instof(JSContext *ctx, JSValue *F, const uint8_t *ip);
static int jq_in(JSContext *ctx, JSValue *F, const uint8_t *ip, int op, uint32_t k);
static int jh_in(JSContext *ctx, JSValue *F, const uint8_t *ip, int op);
static int (*const jit_quick[])(JSContext *, JSValue *, const uint8_t *, int, uint32_t) = {
    jq_getf, jq_putf, jq_getel, jq_instof, jq_in
};
/* those that read no header, as they only call a C function: see jit_late */
static int jh_c(JSContext *ctx, JSValue *F, const uint8_t *pc, int what);
static int jh_c_builtin(JSContext *ctx, JSValue *F, const uint8_t *pc, int what);
static int jh_c_quick(JSContext *ctx, JSValue *F, const uint8_t *pc, int what);
static int jh_c_via(JSContext *ctx, JSValue *F, const uint8_t *pc, int what);
static int jh_c_bound(JSContext *ctx, JSValue *F, const uint8_t *pc, int what);
static uint64_t jh_call(JSContext *ctx, JSValue *F, const uint8_t *pc, int what);
static uint32_t jit_help_at(Jit *j, const void *fn)
{
    if (fn == jh_c || fn == jh_c_builtin || fn == jh_c_quick || fn == jh_c_via || fn == jh_c_bound || fn == jh_call)
        return j->t_late;
    return fn == jh_getf ? j->t_quick[0] : fn == jh_putf ? j->t_quick[1] :
        fn == jh_getel ? j->t_quick[2] : fn == jh_instof ? j->t_quick[3] :
        fn == jh_in ? j->t_quick[4] : j->t_help;
}

/* How many kinds of values one instruction can get code for. It is few for one that has seen many: each new
   version of it, in the next caller too, would find that out again. Two can share a bit. */
static uint32_t *jit_many(Jit *j, const RVFunc *rf, uint32_t pc, uint32_t *bit)
{
    uint32_t h = ((uint32_t)(uintptr_t)rf >> 4) * 0x9e3779b1 + pc;
    *bit = 1u << (h & 31);
    return &j->many[(h >> 5) % countof(j->many)];
}
static int jit_guesses(Jit *j)
{
    uint32_t bit;
    return *jit_many(j, j->f->rf, j->pc, &bit) & bit ? 1 : JIT_DEPTH;
}

/* the instructions, e_*, the registers, JR_*, and the code around all pieces, jit_thunks */
#ifdef __aarch64__
#include "regvm-jit-a64.h"
#else
#ifndef JIT_NO_OPT
#define JIT_OPT /* the second tier, regvm-opt.h */
#endif
#include "regvm-jit-x64.h"
#endif
#include "regvm-jit-free.h"

static void *jit_alloc(Jit *j, size_t n)
{
    void *r;
    n = (n + 7) & ~(size_t)7;
    if (n > j->arena_left) {
        const size_t m = 65536;
        r = jit_realloc(j, NULL, 0, m + 8);
        if (!r) {
            jit_give_up(j);
            return j->spare;
        }
        j->arena = r;
        *(void **)j->arena = j->chunks;
        j->chunks = j->arena;
        j->arena += 8;
        j->arena_left = m;
    }
    r = j->arena;
    j->arena += n;
    j->arena_left -= n;
    return r;
}

static int jt_of(JSValueConst v)
{
    switch (JS_VALUE_GET_TAG(v)) {
    case JS_TAG_INT: return T_INT;
    case JS_TAG_FLOAT64: return T_F64;
    case JS_TAG_BOOL: return T_BOOL;
    case JS_TAG_NULL: return T_NULL;
    case JS_TAG_UNDEFINED: return T_UNDEF;
    case JS_TAG_OBJECT: return T_OBJ;
    case JS_TAG_STRING: return T_STR;
    default: return T_UNK;
    }
}

/* jit_ready makes sure that there is room */
/* Tags of Jit.pins besides the ones of values, and JS_TAG_UNINITIALIZED for a shape: see regvm-jit-weak.h.
   JIT_PIN_STRONG is an object that only machine code has. */
enum { JIT_PIN_HUSK = JS_TAG_NULL, JIT_PIN_SHAPE_HUSK = JS_TAG_UNDEFINED, JIT_PIN_STRONG = JS_TAG_CATCH_OFFSET };
static void js_weakref_free(JSRuntime *rt, JSValue val);
static void jit_pin(Jit *j, JSValue v)
{
    j->pins[j->npin++] = v;
    if (j->cpin - j->npin < JIT_PINS)
        jit_give_up(j);
}
/* machine code of the function that is compiled depends on which object p is. The same one counts once,
   as long as it is in the table. */
static void jit_known(Jit *j, JSObject *p)
{
    JKnown *k = &j->known[((uintptr_t)p >> 5 ^ (uintptr_t)j->f >> 4) % countof(j->known)];
    if (k->f == j->f && k->p == p)
        return;
    *k = (JKnown){ j->f, p };
    j->f->objects++;
    jit_pin(j, JS_DupValueRT(j->rt, JS_MKPTR(JS_TAG_OBJECT, p)));
}
/* gives the references after the first n back */
static void jit_unpin(Jit *j, int n)
{
    if (j->npin > n)
        memset(j->known, 0, sizeof(j->known));
    while (j->npin > n) {
        JSValue v = j->pins[--j->npin];
        if (JS_VALUE_GET_TAG(v) == JIT_PIN_HUSK) {
            js_weakref_free(j->rt, JS_MKPTR(JS_TAG_OBJECT, JS_VALUE_GET_PTR(v)));
        } else if (JS_VALUE_GET_TAG(v) == JIT_PIN_SHAPE_HUSK) {
            js_free_rt(j->rt, JS_VALUE_GET_PTR(v));
        } else if (JS_VALUE_GET_TAG(v) == JIT_PIN_STRONG) {
            JS_FreeValueRT(j->rt, JS_MKPTR(JS_TAG_OBJECT, JS_VALUE_GET_PTR(v)));
        } else if (JS_VALUE_GET_TAG(v) == JS_TAG_UNINITIALIZED) {
            JSShape *sh = JS_VALUE_GET_PTR(v);
            sh->jit_pinned = sh->jit_plain = sh->jit_lazy = FALSE;
            js_free_shape(j->rt, sh);
        } else {
            JS_FreeValueRT(j->rt, v);
        }
    }
}
/* A hashed shape that is shared does not change: one that is pinned is the same as its address,
   and a pointer as its low half (struct state). */
static uint32_t jit_low(const void *p) { return (uint32_t)(uintptr_t)p; }
static uint32_t jit_shape_id(Jit *j, JSShape *sh)
{
    if (!sh->jit_pinned) {
        int i;
        sh->jit_pinned = TRUE;
        sh->jit_plain = sh->is_hashed;
        for (i = 0; i < sh->prop_count; i++) {
            if (get_shape_prop(sh)[i].flags & JS_PROP_TMASK)
                sh->jit_plain = FALSE;
        }
        sh->jit_lazy = sh->is_hashed && sh->prop_count == 3 && get_shape_prop(sh)[2].atom == JS_ATOM_prototype &&
            (get_shape_prop(sh)[2].flags & JS_PROP_TMASK) == JS_PROP_AUTOINIT &&
            !((get_shape_prop(sh)[0].flags | get_shape_prop(sh)[1].flags) & JS_PROP_TMASK);
        js_dup_shape(sh);
        jit_pin(j, JS_MKPTR(JS_TAG_UNINITIALIZED, sh));
    }
    return jit_low(sh);
}

/* ---- the state ---- */

#define SLOT(i) ((i) - j->base)
#define HOME(i) (SLOT(i) * 16)
#define IS_TEMP(i) jit_temp(j, i)

/* the function with slot i in its frame */
static JFunc *jit_owner(Jit *j, int i)
{
    JFunc *f = j->f;
    while (i < f->lo)
        f = f->up;
    return f;
}
static BOOL jit_temp(Jit *j, int i)
{
    JFunc *f;
    if (i >= JIT_SLOTS)
        return FALSE;
    if (i >= j->lo || i < 0)
        return SLOT(i) >= RV_HDR;
    f = jit_owner(j, i);
    return i >= f->lo + f->rf->fofs + RV_HDR;
}
/* The closure state of a frame (CLINIT) is written when the first closure of a local is made, or when something
   can look at the frame. Until then the last slot of the header is this, and no closure has a local. */
#define JIT_LAZY ((JV){ .type = T_CATCH, .kind = K_IMM, .x = 0x7f000000 })
static int jit_lazy_slot(const JFunc *f) { return f->lo + f->rf->fofs + 2; }
static BOOL jit_lazy(const Jit *j, const JFunc *f)
{
    return f->rf->var_ref_count && j->v[jit_lazy_slot(f)].type == T_CATCH;
}
/* whether a closure can have slot i */
static BOOL jit_captured(Jit *j, int i) 
{
    JFunc *f;
    if (i >= JIT_SLOTS)
        return FALSE;
    f = jit_owner(j, i);
    return f->rf->var_ref_count && !jit_temp(j, i) && !jit_lazy(j, f);
}
/* for (i = 0; jit_each(j, &i); i++): all slots, and then those of the objects that are not made */
static inline BOOL jit_each(const Jit *j, int *i)
{
    if (*i < j->total)
        return TRUE;
    if (*i < JIT_SLOTS)
        *i = JIT_SLOTS;
    return *i < JIT_SLOTS + j->nv;
}

/* the number of a double for K_IMM */
static uint32_t jit_dbl(Jit *j, uint64_t d)
{
    int i;
    for (i = j->ndbl - 1; i >= 0 && i >= j->ndbl - 32; i--) {
        if (j->dbl[i] == d)
            return i;
    }
    if (j->ndbl == j->cdbl) {
        jit_give_up(j);
        j->ndbl--;
    }
    j->dbl[j->ndbl] = d;
    return j->ndbl++;
}

static size_t jit_snap_size(int n) { return (sizeof(JSnap) + n * sizeof(((JSnap *)0)->e[0]) + 7) & ~(size_t)7; }

static inline BOOL jit_any(const JV *v)
{
    _Static_assert(sizeof(JV) == 12, "JV");
    return (((const uint32_t *)v)[0] | ((const uint32_t *)v)[1] | ((const uint32_t *)v)[2]) != 0;
}

/* the slots from i to end that have something, to s */
static int jit_snap_part(Jit *j, JSnap *s, int n, int i, int end)
{
    for (; i < end; i++) {
        const JV *v = &j->v[i];
        if (jit_any(v)) {
            s->e[n] = *v;
            s->e[n++].slot = i;
        }
    }
    return n;
}

/* the state now. With cold it is there until the next compilation. */
static JSnap *jit_snap(Jit *j, BOOL cold)
{
    int n;
    JSnap *s, *to;
    if (j->nscratch + jit_snap_size(JIT_ALL_SLOTS) > JIT_SCRATCH) {
        jit_give_up(j);
        j->nscratch = 0;
    }
    s = (JSnap *)((uint8_t *)j->scratch + j->nscratch);
    n = jit_snap_part(j, s, 0, 0, j->total);
    n = jit_snap_part(j, s, n, JIT_SLOTS, JIT_SLOTS + j->nv);
    n = jit_snap_part(j, s, n, j->facts ? JIT_ALL : FACT_EPOCH, JIT_ALL_SLOTS);
    s->base = NULL;
    s->n = n;
    if (cold) {
        j->nscratch += jit_snap_size(n);
        return s;
    }
    to = jit_alloc(j, jit_snap_size(n));
#ifdef JIT_STATS
    j->used_by[1] += jit_snap_size(n) + sizeof(JVer);
#endif
    memcpy(to, s, jit_snap_size(n));
    return to;
}

/* What s is without s2, which has no base either: to e, and the number of them. */
static int jit_snap_diff(const JSnap *s, const JSnap *s2, JSnap *to)
{
    static const JV zero;
    int i = 0, k = 0, n = 0;
    while (i < s->n || k < s2->n) {
        int a = i < s->n ? s->e[i].slot : INT32_MAX, b = k < s2->n ? s2->e[k].slot : INT32_MAX;
        const JV *v = a <= b ? &s->e[i] : &zero;
        if (a != b || memcmp(v, &s2->e[k], sizeof(JV))) {
            if (to) {
                to->e[n] = *v;
                to->e[n].slot = min_int(a, b);
            }
            n++;
        }
        i += a <= b;
        k += b <= a;
    }
    return n;
}

/* A state of cold for a stub. Those of one piece of code differ little, so most are kept as what is not
   the same as in the last one that was kept as a whole. */
static const JSnap *jit_keep(Jit *j, const JSnap *s)
{
    JSnap *to;
    int n;
    if (j->kept && (j->kept_of == s || (j->kept_of->n == s->n && !memcmp(j->kept_of->e, s->e, s->n * sizeof(s->e[0])))))
        return j->kept;
    j->kept_of = s;
    if (j->kept_full) {
        n = jit_snap_diff(s, j->kept_full, NULL);
        if (!n)
            return j->kept = j->kept_full;
        if (n <= s->n / 2) {
            to = jit_alloc(j, jit_snap_size(n));
#ifdef JIT_STATS
            j->used_by[0] += jit_snap_size(n);
#endif
            to->base = j->kept_full;
            to->n = n;
            jit_snap_diff(s, j->kept_full, to);
            return j->kept = to;
        }
    }
    to = jit_alloc(j, jit_snap_size(s->n));
#ifdef JIT_STATS
    j->used_by[0] += jit_snap_size(s->n);
#endif
    memcpy(to, s, jit_snap_size(s->n));
    return j->kept = j->kept_full = to;
}

static void jit_func(Jit *j, JFunc *f)
{
    JFunc *top;
    for (top = f; top->up; top = top->up)
        ;
    /* they cost memory in each stub, and are of little use where nothing is inlined */
    j->facts = top->hot;
    j->f = f;
    j->ctx = f->rf->realm;
    j->lo = f->lo;
    j->base = f->lo + f->rf->fofs;
    j->total = j->base + f->rf->fsize;
}

static int jroot(Jit *j, int i)
{
    return j->v[i].kind == K_ALIAS ? (int)j->v[i].x : i;
}
#include "regvm-jit-facts.h"

static void jit_state1(Jit *j, const JV *e)
{
    JV *v = &j->v[e->slot];
    *v = *e;
    v->slot = 0;
}
static void jit_state(Jit *j, const JSnap *s)
{
    int i;
    const JSnap *t;
    memset(j->v, 0, sizeof(JV) * j->total);
    memset(j->v + JIT_SLOTS, 0, sizeof(JV) * JIT_VSLOTS);
    j->nv = 0;
    memset(&j->v[FACT_EPOCH], 0, sizeof(JV));
    memset(j->gmap, 0, sizeof(j->gmap));
    memset(j->xmap, 0, sizeof(j->xmap));
    memset(j->kstr, 0, sizeof(j->kstr));
    jit_no_facts(j);
    j->pin = j->xpin = 0;
    j->change++;
    if (!s)
        return;
    for (i = 0; s->base && i < s->base->n; i++)
        jit_state1(j, &s->base->e[i]);
    for (i = 0; i < s->n; i++)
        jit_state1(j, &s->e[i]);
    for (t = s; t; t = t->base) {
        for (i = 0; i < t->n; i++) {
            JV v = j->v[t->e[i].slot];
            if (v.kind == K_REG && IS_FACT(t->e[i].slot))
                jit_fmap(j, &v)[v.reg] = (t->e[i].slot - JIT_ALL) / 2 + 1;
            else if (v.kind == K_REG)
                (v.type == T_F64 ? j->xmap : j->gmap)[v.reg] = t->e[i].slot + 1;
            else if (v.kind == K_HEAD)
                j->nv = max_int(j->nv, t->e[i].slot + 1 - JIT_SLOTS + v.reg);
        }
    }
}

/* the value of slot i now, for machine code that waits in a stub */
static JSValue jit_actual(Jit *j, JSValue *F, int i)
{
    const JV *v = &j->v[i];
    if (v->kind == K_ALIAS)
        return jit_actual(j, F, v->x);
    if ((v->flags & JF_FUN) && (v->flags & JF_DIRTY))
        return JS_MKPTR(JS_TAG_OBJECT, (void *)((uintptr_t)j->rt >> 32 << 32 | v->x));
    if (v->kind == K_IMM)
        return v->type == T_F64 ? __JS_NewFloat64(j->ctx, uint64_as_float64(j->dbl[v->x])) :
            JS_MKVAL(jt_tag[v->type], v->x);
    if (v->kind == K_REG) {
        JSValue r;
        r.tag = jt_tag[v->type];
        r.u.uint64 = j->save[v->reg + (v->type == T_F64 ? 16 : 0)];
        return r;
    }
    if (v->kind == K_VIRT || v->kind == K_HEAD)
        return JS_UNDEFINED;
    return F[SLOT(i)];
}

static const JSValue *jhint(Jit *j, int i)
{
    i = jroot(j, i);
    return j->hinted[i] ? &j->hint[i] : NULL;
}

/* ---- jumps to code out of the way ---- */

static int jit_cold(Jit *j, int kind)
{
    JCold *c;
    if (j->ncold == JIT_COLD) {
        jit_give_up(j);
        j->ncold--;
    }
    c = &j->cold[j->ncold];
    memset(c, 0, sizeof(*c));
    c->kind = kind;
    c->f = j->f;
    c->pc = j->pc;
    c->s = jit_snap(j, TRUE);
    c->gen = j->change;
    return j->ncold++;
}

static void jit_site(Jit *j, int c, uint32_t at)
{
    JCold *k = &j->cold[c];
    if (k->nsite == JSITES)
        JIT_BUG(j);
    else
        k->site[k->nsite++] = at;
}
static void jit_jcc(Jit *j, int cc, int c) { jit_site(j, c, e_jcc(j, cc)); }
static void jit_jmp(Jit *j, int c) { jit_site(j, c, e_jmp(j)); }

/* the way of a check that fails: this instruction is compiled again for what is found then */
static int jit_fail(Jit *j)
{
    int c = j->ncold - 1;
    if (c >= 0 && j->cold[c].kind == S_NEXT && j->cold[c].pc == j->pc && j->cold[c].f == j->f &&
        j->cold[c].gen == j->change && j->cold[c].depth == j->depth + 1 &&
        j->cold[c].nsite < JSITES)
        return c;
    c = jit_cold(j, S_NEXT);
    j->cold[c].depth = j->depth + 1;
    return c;
}

/* the same when a prototype has changed. That is not a sign of many kinds of objects. */
static int jit_fail_epoch(Jit *j)
{
    int c = jit_fail(j);
    if (j->f->epochs < 100) {
        j->f->epochs++;
        c = jit_cold(j, S_NEXT);
        j->cold[c].depth = j->depth;
        j->cold[c].mode = 1;
    }
    return c;
}

/* compiles pc later, with what is known now */
static int jit_later(Jit *j, uint32_t pc)
{
    int c = jit_cold(j, S_NEXT);
    j->cold[c].pc = pc;
    return c;
}

/* ---- registers ---- */

static void jit_vmake(Jit *j, int h);
static void jit_store(Jit *j, int i)
{
    JV *v = &j->v[i];
    int h = HOME(i);
    if (v->kind == K_VIRT)
        jit_vmake(j, v->x);
    if (!(v->flags & JF_DIRTY))
        return;
    if (v->kind == K_REG) {
        /* jit_ralloc does this in the middle of an instruction, which can have a value in JR_X */
        if (v->type == T_F64)
            e_movsd_store(j, v->reg, JR_F, -1, h);
        else
            e_store(j, 1, v->reg, JR_F, h);
    } else if (v->flags & JF_FUN) {
        e_ptr(j, JR_X, (void *)((uintptr_t)j->rt >> 32 << 32 | v->x));
        e_store(j, 1, JR_X, JR_F, h);
    } else if (v->type == T_F64) {
        e_movi(j, JR_X, j->dbl[v->x]);
        e_store(j, 1, JR_X, JR_F, h);
    } else {
        e_stim(j, 1, JR_F, -1, h, v->x);
    }
    if (!(v->flags & JF_TAG))
        e_stim(j, 1, JR_F, -1, h + 8, jt_tag[v->type]);
    v->flags = (v->flags | JF_TAG) & ~JF_DIRTY;
    j->change++;
}

/* the value of slot i is in the frame only */
static void jit_unreg(Jit *j, int i)
{
    JV *v = &j->v[i];
    if (v->kind == K_REG)
        (v->type == T_F64 ? j->xmap : j->gmap)[v->reg] = 0;
    if (v->type != T_OBJ)
        v->x = 0;
    v->kind = K_MEM;
    v->reg = 0;
    v->flags &= JF_HELD | JF_ARR | JF_FUN;
    j->change++;
}

static int jit_ralloc(Jit *j, uint16_t *map, uint32_t all, uint32_t *pin, uint32_t *use)
{
    int r, best = -1, x = map == j->xmap;
    uint32_t no = *pin | (x ? 0 : j->hold);
    /* one that is free, else one that only a fact has, which needs no store */
    for (r = 0; r < 16; r++) {
        if (!(all >> r & 1) || (no >> r & 1))
            continue;
        if (!map[r] && !j->fmap[x][r]) {
            best = r;
            break;
        }
        if (best < 0 || (map[r] != 0) < (map[best] != 0) ||
            ((map[r] != 0) == (map[best] != 0) && use[r] < use[best]))
            best = r;
    }
    if (best < 0) {
        JIT_BUG(j);
        best = __builtin_ctz(all);
    }
    if (map[best]) {
        int i = map[best] - 1;
        jit_store(j, i);
        jit_unreg(j, i);
    }
    jit_reg_taken(j, x, best);
    *pin |= 1u << best;
    use[best] = ++j->clock;
    return best;
}
static int jit_galloc(Jit *j)
{
    int r = jit_ralloc(j, j->gmap, JR_GPRS, &j->pin, j->guse);
    j->kstr[r] = NULL;
    return r;
}
/* the constant string in slot i, or NULL when it is another value, or not known */
static const JSString *jit_constant_of(Jit *j, int i)
{
    const JV *v = &j->v[jroot(j, i)];
    return v->type == T_STR && v->kind == K_REG ? j->kstr[v->reg] : NULL;
}
static int jit_xalloc(Jit *j) { return jit_ralloc(j, j->xmap, JR_XMMS, &j->xpin, j->xuse); }

static void jit_bind(Jit *j, int i, int r)
{
    JV *v = &j->v[i];
    if (v->kind == K_MEM && !(v->flags & JF_DIRTY))
        v->flags |= JF_TAG;
    v->kind = K_REG;
    v->reg = r;
    if (v->type != T_OBJ)
        v->x = 0;
    (v->type == T_F64 ? j->xmap : j->gmap)[r] = i + 1;
    j->change++;
}

/* the payload of slot i, whose type is known and not F64, in a register */
static int jit_g(Jit *j, int i)
{
    JV *v;
    int r;
    i = jroot(j, i);
    v = &j->v[i];
    if (v->kind == K_VIRT)
        jit_vmake(j, v->x);
    if (v->kind == K_REG) {
        r = v->reg;
        j->pin |= 1u << r;
        j->guse[r] = ++j->clock;
        return r;
    }
    r = jit_galloc(j);
    if (v->kind == K_IMM)
        e_movi(j, r, v->x);
    else if (v->flags & JF_DIRTY)
        e_ptr(j, r, (void *)((uintptr_t)j->rt >> 32 << 32 | v->x));
    else
        e_load(j, v->type >= T_OBJ, r, JR_F, HOME(i));
    jit_bind(j, i, r);
    return r;
}

/* The value of slot i, which has no register and is no K_IMM, into r, which the slot does not get. An
   object that is a constant here may not be in the frame. */
static void jit_mem_to(Jit *j, int i, int r)
{
    const JV *v = &j->v[i];
    if (v->flags & JF_DIRTY)
        e_ptr(j, r, (void *)((uintptr_t)j->rt >> 32 << 32 | v->x));
    else
        e_load(j, v->type >= T_OBJ || v->type == T_UNK || v->type == T_F64, r, JR_F, HOME(i));
}

/* the number in slot i as a double. An int is converted into a register that no slot has. */
static int jit_x(Jit *j, int i)
{
    JV *v;
    int r;
    i = jroot(j, i);
    v = &j->v[i];
    if (v->type == T_F64 && v->kind == K_REG) {
        r = v->reg;
        j->xpin |= 1u << r;
        j->xuse[r] = ++j->clock;
        return r;
    }
    r = jit_xalloc(j);
    if (v->type == T_INT) {
        if (v->kind == K_IMM) {
            e_movi(j, JR_X, float64_as_uint64((int32_t)v->x));
            e_movq_xr(j, r, JR_X);
        } else if (v->kind == K_REG) {
            e_cvt_i2d(j, 0, r, v->reg);
        } else {
            e_cvt_m2d(j, r, JR_F, HOME(i));
        }
        return r;
    }
    if (v->kind == K_IMM) {
        e_movi(j, JR_X, j->dbl[v->x]);
        e_movq_xr(j, r, JR_X);
    } else {
        e_movsd_load(j, r, JR_F, -1, HOME(i));
    }
    jit_bind(j, i, r);
    return r;
}

/* ---- references ---- */

static void jit_incref(Jit *j, int r) { e_incm(j, r, -4); }

static uint32_t jit_live(uint16_t *map)
{
    uint32_t m = 0;
    int r;
    for (r = 0; r < 16; r++)
        m |= (uint32_t)(map[r] != 0) << r;
    return m;
}

/* a reference of the value in the register r is given back. tag: its tag, or the tag is in the
   register tagreg */
static void jit_decref(Jit *j, int r, int tag, int tagreg)
{
    int c;
    e_decm(j, r, -4);
    c = jit_cold(j, C_FREE);
    j->cold[c].reg = r;
    j->cold[c].tag = tag;
    j->cold[c].tagreg = tagreg;
    j->cold[c].live_g = (jit_live(j->gmap) | jit_live(j->fmap[0]) | j->pin | j->hold) & JR_GPRS & ~JR_SAVED;
    j->cold[c].live_x = jit_live(j->xmap) | jit_live(j->fmap[1]) | j->xpin;
    jit_jcc(j, CC_LE, c);
    j->cold[c].back = j->p - j->buf;
}

/* whether slot i has an object that is a constant here: one more or one less reference of it */
static BOOL jit_ref_const(Jit *j, const JV *v, int more)
{
    int32_t disp;
    int b;
    if (v->type != T_OBJ || !(v->flags & JF_FUN))
        return FALSE;
    b = e_at(j, (void *)(((uintptr_t)j->rt >> 32 << 32 | v->x) - 4), &disp);
    if (more)
        e_incm(j, b, disp);
    else
        e_decm(j, b, disp); /* never the last one: the JIT has one */
    return TRUE;
}

/* gives every value that has no reference of its own one: before something can be freed */
static void jit_settle1(Jit *j, int i)
{
    JV *v = &j->v[i];
    int r = v->reg;
    if (!(v->flags & JF_OWED))
        return;
    if (jit_ref_const(j, v, 1)) {
        v->flags &= ~JF_OWED;
        j->change++;
        return;
    }
    if (v->kind != K_REG) {
        r = JR_X;
        e_load(j, 1, JR_X, JR_F, HOME(i));
    }
    jit_incref(j, r);
    v->flags &= ~JF_OWED;
    j->change++;
}
static void jit_settle(Jit *j)
{
    int i;
    for (i = 0; jit_each(j, &i); i++)
        jit_settle1(j, i);
}
/* The same before something is given back that is not in the heap any more, or that slot no has: a value that is
   still in the heap as the facts say is safe without a reference. */
static void jit_settle_but(Jit *j, int no)
{
    int i;
    for (i = 0; jit_each(j, &i); i++) {
        if ((j->v[i].flags & JF_OWED) && !(j->v[i].n && jit_kept(j, j->v[i].n, no, 0)))
            jit_settle1(j, i);
    }
}

/* the reference that slot i has is given back. The slot is not changed. */
static void jit_release(Jit *j, int i)
{
    JV *v = &j->v[i];
    uint8_t *at;
    int r;
    if (!T_IS_REF(v->type) || (v->flags & JF_HELD) || v->kind == K_ALIAS || v->kind == K_VIRT)
        return;
    if (i != j->lo && jit_ref_const(j, v, 0))
        return;
    if (v->type != T_UNK) {
        r = JR_X;
        if (v->kind == K_REG)
            r = v->reg;
        else
            e_load(j, 1, JR_X, JR_F, HOME(i));
        jit_decref(j, r, jt_tag[v->type], -1);
        return;
    }
    e_load(j, 1, JR_Y, JR_F, HOME(i) + 8);
    e_alu(j, 0, X_TEST, JR_Y, JR_Y);
    at = e_jcc8(j, CC_NS);
    e_load(j, 1, JR_X, JR_F, HOME(i));
    jit_decref(j, JR_X, 0, JR_Y);
    e_here8(j, at);
}

/* the temp i, a copy of a local, gets a value of its own */
static void jit_own_copy(Jit *j, int i, int to_mem)
{
    JV *v = &j->v[i], *r;
    int root, t, n;
    uint8_t *at;
    if (v->kind != K_ALIAS)
        return;
    root = v->x;
    r = &j->v[root];
    t = r->type;
    if (r->kind == K_MEM)
        jit_store(j, root);
    if (t == T_UNK) {
        e_copy16(j, HOME(root), HOME(i));
        e_load(j, 0, JR_X, JR_F, HOME(root) + 8);
        e_alu(j, 0, X_TEST, JR_X, JR_X);
        at = e_jcc8(j, CC_NS);
        e_load(j, 1, JR_X, JR_F, HOME(root));
        jit_incref(j, JR_X);
        e_here8(j, at);
        memset(v, 0, sizeof(*v));
    } else if (r->kind == K_IMM || r->kind == K_VIRT) {
        *v = *r;
        v->flags = r->kind == K_IMM ? JF_DIRTY : 0;
    } else if (to_mem) {
        if (r->kind == K_REG) {
            if (t == T_F64)
                e_movsd_store(j, r->reg, JR_F, -1, HOME(i));
            else
                e_store(j, 1, r->reg, JR_F, HOME(i));
            n = r->reg;
        } else {
            n = JR_X;
            e_load(j, 1, JR_X, JR_F, HOME(root));
            e_store(j, 1, JR_X, JR_F, HOME(i));
        }
        if (t >= T_OBJ)
            jit_incref(j, n);
        e_stim(j, 1, JR_F, -1, HOME(i) + 8, jt_tag[t]);
        *v = (JV){ .type = t, .flags = r->flags & JF_ARR, .x = jit_x_of(r), .n = r->n };
    } else {
        int src = t == T_F64 ? jit_x(j, root) : jit_g(j, root);
        n = t == T_F64 ? jit_xalloc(j) : jit_galloc(j);
        if (t == T_F64)
            e_movaps(j, n, src);
        else
            e_mov(j, 1, n, src);
        if (t >= T_OBJ)
            jit_incref(j, n);
        r = &j->v[root];
        *v = (JV){ .type = t, .flags = (r->flags & JF_ARR), .x = jit_x_of(r), .n = r->n };
        jit_bind(j, i, n);
        v->flags = (r->flags & JF_ARR) | JF_DIRTY;
    }
    if (j->hinted[root]) {
        j->hint[i] = j->hint[root];
        j->hinted[i] = 1;
    } else {
        j->hinted[i] = 0;
    }
    j->change++;
}

/* The parameter i, which is a copy of a local of a caller, gets its place in the frame. The caller has the
   reference as long as this function runs. */
static void jit_lend(Jit *j, int i)
{
    JV *v = &j->v[i], *r;
    int root;
    if (v->kind != K_ALIAS)
        return;
    root = v->x;
    r = &j->v[root];
    if (r->type == T_UNK) {
        e_copy16(j, HOME(root), HOME(i));
        *v = (JV){ .flags = JF_LENT };
    } else if (r->kind == K_VIRT) {
        *v = *r;
    } else if (r->kind == K_IMM || (r->flags & JF_FUN)) {
        *v = *r;
        v->flags = (r->flags & (JF_FUN | JF_ARR)) | JF_DIRTY | (r->type >= T_OBJ ? JF_LENT : 0);
        v->kind = r->kind == K_IMM ? K_IMM : K_MEM;
        v->reg = 0;
    } else {
        if (r->kind == K_REG && r->type == T_F64) {
            e_movsd_store(j, r->reg, JR_F, -1, HOME(i));
        } else if (r->kind == K_REG) {
            e_store(j, 1, r->reg, JR_F, HOME(i));
        } else {
            e_load(j, 1, JR_X, JR_F, HOME(root));
            e_store(j, 1, JR_X, JR_F, HOME(i));
        }
        e_stim(j, 1, JR_F, -1, HOME(i) + 8, jt_tag[r->type]);
        *v = (JV){ .type = r->type, .flags = (r->flags & JF_ARR) | (r->type >= T_OBJ ? JF_LENT : 0),
                   .x = jit_x_of(r), .n = r->n };
    }
    j->hinted[i] = j->hinted[root];
    j->hint[i] = j->hint[root];
    j->change++;
}
/* No slot below end is a copy of another one: a temp has a value of its own, in the frame. The parameters
   below slot keep stay copies, but not too many for JSite. */
static void jit_no_copies(Jit *j, int end, int keep)
{
    int i, n = 0;
    JFunc *last = NULL, *f;
    for (i = 0; i < end; i++) {
        if (j->v[i].kind != K_ALIAS)
            continue;
        if (i < keep && !IS_TEMP(i)) {
            f = jit_owner(j, i);
            n = f == last ? n + 1 : 1;
            last = f;
            /* jit_headers reads the function */
            if (i != f->lo && n <= JSITE_COPIES)
                continue;
        }
        if (IS_TEMP(i))
            jit_own_copy(j, i, TRUE);
        else
            jit_lend(j, i);
    }
}

static void jit_unalias(Jit *j, int root)
{
    int i;
    /* a field can have copies in the callers too */
    for (i = root >= JIT_SLOTS ? 0 : j->base + RV_HDR; i < j->total; i++) {
        if (j->v[i].kind == K_ALIAS && (int)j->v[i].x == root)
            jit_own_copy(j, i, FALSE);
    }
}

/* slot i has no value any more that anything reads */
/* Jit.low ends: its register is free */
static void jit_low_end(Jit *j)
{
    if (j->low) {
        j->hold &= ~(1u << j->low_r);
        j->low = 0;
    }
}

static void jit_drop(Jit *j, int i)
{
    JV *v = &j->v[i];
    if (j->low == i + 1)
        jit_low_end(j);
    if (v->kind == K_REG)
        (v->type == T_F64 ? j->xmap : j->gmap)[v->reg] = 0;
    memset(v, 0, sizeof(*v));
    j->hinted[i] = 0;
    j->change++;
}

/* whether a temp has a reference that its reader gives back */
static BOOL jit_owns(Jit *j, int i)
{
    JV *v = &j->v[i];
    return IS_TEMP(i) && v->kind != K_ALIAS && v->kind != K_VIRT && T_IS_REF(v->type) && !(v->flags & JF_OWED);
}

/* an instruction has read the operand i: a temp is gone then */
static void jit_consume(Jit *j, int i)
{
    if (i < 0 || !IS_TEMP(i))
        return;
    if (j->v[i].kind != K_ALIAS)
        jit_unalias(j, i);
    if (jit_owns(j, i)) {
        jit_settle_but(j, i);
        jit_release(j, i);
    }
    jit_drop(j, i);
}

/* the value r, which is in no slot, gets a reference of its own */
static void jit_own(Jit *j, JV *r)
{
    if (r->flags & JF_OWED) {
        jit_incref(j, r->reg);
        r->flags &= ~JF_OWED;
    }
}

/* slot i gets the value r: a register that is pinned and that no slot has, or a constant. What a
   local had before is given back. */
static void jit_assign(Jit *j, int i, JV r, const JSValue *h)
{
    JV *v = &j->v[i], old;
    int tag;
    jit_unalias(j, i);
    if (!IS_TEMP(i) && T_IS_REF(v->type) && !(v->flags & JF_HELD)) {
        if (!(r.n && jit_kept(j, r.n, i, 0)))
            jit_own(j, &r);
        jit_settle_but(j, i);
        jit_release(j, i);
    }
    old = *v;
    tag = old.type == r.type && old.type != T_UNK && (old.kind == K_MEM || (old.flags & JF_TAG));
    jit_drop(j, i);
    *v = r;
    v->flags = (r.flags & (JF_OWED | JF_ARR)) | JF_DIRTY | (tag ? JF_TAG : 0);
    if (r.kind == K_REG)
        (r.type == T_F64 ? j->xmap : j->gmap)[r.reg] = i + 1;
    if (r.kind == K_VIRT) {
        v->flags = 0;
        /* a closure can read it */
        if (jit_captured(j, i))
            jit_store(j, i);
    } else if (h) {
        j->hint[i] = *h;
        j->hinted[i] = 1;
    }
}

/* the same for a value of an unknown type, with its reference, in two registers */
static void jit_assign2(Jit *j, int i, int r, int rtag, const JSValue *h)
{
    JV *v = &j->v[i];
    jit_unalias(j, i);
    if (!IS_TEMP(i) && T_IS_REF(v->type) && !(v->flags & JF_HELD)) {
        jit_settle_but(j, i);
        jit_release(j, i);
    }
    jit_drop(j, i);
    e_store(j, 1, r, JR_F, HOME(i));
    e_store(j, 1, rtag, JR_F, HOME(i) + 8);
    if (h) {
        j->hint[i] = *h;
        j->hinted[i] = 1;
    }
}

/* everything into the frames, as the loop has it. The registers keep what they have. */
static void jit_vall(Jit *j);
static void jit_flush1(Jit *j)
{
    int i;
    jit_vall(j);
    for (i = 0; i < j->total; i++)
        jit_store(j, i);
    jit_settle(j);
}
static void jit_flush(Jit *j)
{
    jit_no_copies(j, j->total, 0);
    jit_flush1(j);
}
static void jit_noregs(Jit *j)
{
    int i;
    jit_low_end(j);
    for (i = 0; i < j->total; i++) {
        if (j->v[i].kind == K_REG || (j->v[i].kind == K_IMM && j->v[i].type < T_NULL))
            jit_unreg(j, i);
    }
    memset(j->kstr, 0, sizeof(j->kstr));
    for (i = 0; i < JFACTS; i++)
        jit_fact_unreg(j, i);
    j->pin = j->xpin = 0;
}

/* the locals below slot end that a closure has can be others. They are in the frame. */
static void jit_forget_captured(Jit *j, int end)
{
    int i;
    for (i = 1; i < end; i++) {
        if (jit_captured(j, i) && i != jit_owner(j, i)->lo)
            jit_drop(j, i);
    }
}

/* after something that can run other code: shapes can be others, and so can locals that a closure
   has */
static void jit_forget(Jit *j)
{
    int i;
    jit_set_epoch(j, FALSE);
    jit_no_facts(j);
    for (i = 1; jit_each(j, &i); i++) {
        if (j->v[i].flags & JF_FUN)
            continue;
        j->v[i].x = j->v[i].kind == K_MEM ? 0 : j->v[i].x;
    }
    jit_forget_captured(j, j->total);
    j->change++;
}

/* ---- types ---- */

/* the type of slot i. When it is not known, it is checked to be what it is while this is
   compiled, or it stays unknown after too many of such checks here. -1 when nothing is known of
   the value yet: the instruction is compiled later. */
static int jit_need(Jit *j, int i)
{
    const JSValue *h;
    int t;
    i = jroot(j, i);
    if (j->v[i].type != T_UNK)
        return j->v[i].type;
    h = jhint(j, i);
    if (!h)
        return -1;
    t = jt_of(*h);
    if (t == T_UNK || j->depth >= jit_guesses(j))
        return T_UNK;
    e_alumi(j, 0, X_CMP, JR_F, -1, HOME(i) + 8, jt_tag[t]);
    jit_jcc(j, CC_NE, jit_fail(j));
    j->v[i].type = t;
    j->change++;
    return t;
}

/* an operand: a slot or a constant */
typedef struct JOp {
    int i;
    const JSValue *k;
    int t;
    uint32_t kx;
    BOOL keep;        /* a temp that is still read after this */
} JOp;

static JOp jop(Jit *j, int slot) { return (JOp){ .i = slot + j->base }; }
static JOp jopk(Jit *j, int k) { return (JOp){ .i = -1, .k = &j->f->rf->k[k], .kx = k }; }

static BOOL jop_need(Jit *j, JOp *o)
{
    o->t = o->k ? jt_of(*o->k) : jit_need(j, o->i);
    return o->t >= 0;
}
static const JSValue *jop_hint(Jit *j, const JOp *o) { return o->k ? o->k : jhint(j, o->i); }
static int jop_g(Jit *j, const JOp *o)
{
    int r;
    if (!o->k)
        return jit_g(j, o->i);
    r = jit_galloc(j);
    e_movi(j, r, o->t >= T_OBJ ? o->k->u.uint64 : (uint32_t)o->k->u.uint64);
    return r;
}
static int jop_x(Jit *j, const JOp *o)
{
    int r;
    if (!o->k)
        return jit_x(j, o->i);
    r = jit_xalloc(j);
    e_movi(j, JR_X, o->t == T_INT ? float64_as_uint64(JS_VALUE_GET_INT(*o->k)) : o->k->u.uint64);
    e_movq_xr(j, r, JR_X);
    return r;
}
/* whether an int operand is a constant, and which */
static BOOL jop_imm(Jit *j, const JOp *o, int32_t *v)
{
    int i;
    if (o->k) {
        *v = JS_VALUE_GET_INT(*o->k);
        return TRUE;
    }
    i = jroot(j, o->i);
    *v = j->v[i].x;
    return j->v[i].kind == K_IMM;
}
static BOOL jnum(const JSValue *h, double *d)
{
    if (!h || !(JS_VALUE_GET_TAG(*h) == JS_TAG_INT || JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(*h))))
        return FALSE;
    *d = JS_VALUE_GET_TAG(*h) == JS_TAG_INT ? JS_VALUE_GET_INT(*h) : JS_VALUE_GET_FLOAT64(*h);
    return TRUE;
}

/* slot i gets a reference of its own instead of the one that the caller lends */
static void jit_unlend1(Jit *j, int i)
{
    JV *v = &j->v[i];
    uint8_t *at = NULL;
    int r = v->reg;
    if (!(v->flags & JF_LENT))
        return;
    v->flags &= ~JF_LENT;
    j->change++;
    if (v->type != T_UNK && v->type < T_OBJ)
        return;
    if (v->kind != K_REG) {
        jit_store(j, i);
        r = JR_X;
        if (v->type == T_UNK) {
            e_alumi(j, 1, X_CMP, JR_F, -1, HOME(i) + 8, 0);
            at = e_jcc8(j, CC_GE);
        }
        e_load(j, 1, JR_X, JR_F, HOME(i));
    }
    jit_incref(j, r);
    if (at)
        e_here8(j, at);
}
static void jit_unlend(Jit *j)
{
    int i;
    for (i = 0; i < j->total; i++)
        jit_unlend1(j, i);
}
/* the slots of the frame from lo to hi that are lent, for JSite.lent */
static uint64_t jit_lent(Jit *j, int lo, int hi)
{
    uint64_t m = 0;
    int i;
    for (i = lo; i < hi && i < lo + 64; i++)
        m |= (uint64_t)((j->v[i].flags & JF_LENT) != 0) << (i - lo);
    return m;
}

/* ---- versions ---- */

/* Before code that several ways reach: constants in registers, and each temp a value of its own. What only
   the callers have stays as it is, and a parameter of an inlined function that nothing writes to. */
static int jit_vuser_below(Jit *j, int end, int res, int lo, int hi);
static void jit_normal(Jit *j)
{
    int i;
    j->pin = j->xpin = 0;
    for (i = j->nv > 1 ? 0 : j->base + RV_HDR; i < j->total; i++) {
        if (i < j->base + RV_HDR && (j->v[i].kind != K_ALIAS || j->v[i].x < JIT_SLOTS))
            continue;
        jit_own_copy(j, i, FALSE);
        j->pin = j->xpin = 0;
    }
    i = j->lo;
    if (j->f->up && !j->f->rf->arg_put)
        i += 1 + j->f->rf->arg_count;
    for (; jit_each(j, &i); i++) {
        JV *v = &j->v[i];
        if (v->kind != K_IMM || v->type >= T_CATCH)
            continue;
        if (v->type == T_F64)
            jit_x(j, i);
        else
            jit_g(j, i);
        j->pin = j->xpin = 0;
    }
    /* the locals of the callers that a function which is not made can write to */
    for (i = 1; i < j->lo && j->nv > 1; i++) {
        JV *v = &j->v[i];
        if (v->kind != K_IMM || v->type >= T_CATCH || jit_vuser_below(j, j->total, -1, i, i + 1) < 0)
            continue;
        if (v->type == T_F64)
            jit_x(j, i);
        else
            jit_g(j, i);
        j->pin = j->xpin = 0;
    }
    jit_settle(j);
}

/* how much is lost in a version for s with the state now, or -1 when it does not fit */
static int jit_loss(Jit *j, const JSnap *s)
{
    int i, n = 0, loss = 0;
    for (i = 0; jit_each(j, &i); i++) {
        const JV *v = &j->v[i];
        int t = T_UNK;
        uint32_t x = 0;
        JV copy;
        if (i == JIT_SLOTS) {
            /* whether there is room, which a version need not know */
            if (n < s->n && s->e[n].slot == i && s->e[n++].x != v->x)
                return -1;
            continue;
        }
        if (v->kind == K_ALIAS) {
            if (n < s->n && s->e[n].slot == i && s->e[n].kind == K_ALIAS && s->e[n].x == v->x) {
                n++;
                continue;
            }
            /* jit_go makes it one */
            loss += 2;
            copy = j->v[v->x];
            copy.flags = (copy.flags & (JF_ARR | JF_FUN)) |
                (!IS_TEMP(i) && T_IS_REF(copy.type) ? JF_LENT : 0);
            v = &copy;
        }
        if (v->kind >= K_VIRT) {
            if (n == s->n || s->e[n].slot != i || s->e[n].kind != v->kind || s->e[n].x != v->x || s->e[n].reg != v->reg)
                return -1;
            n++;
            continue;
        }
        if (n < s->n && s->e[n].slot == i) {
            const JV *w = &s->e[n++];
            if (w->kind >= K_VIRT)
                return -1;
            if (w->kind == K_ALIAS)
                return -1;
            if (w->kind == K_IMM && w->type < T_NULL &&
                (v->kind != K_IMM || v->type != w->type ||
                 (w->type == T_F64 ? j->dbl[v->x] != j->dbl[w->x] : v->x != w->x)))
                return -1;
            t = w->type;
            x = w->type == T_OBJ ? w->x : 0;
            if (t != T_UNK && t != v->type)
                return -1;
            if ((w->flags & JF_ARR) && !(v->flags & JF_ARR))
                return -1;
            if ((w->flags & JF_LENT) && !(v->flags & JF_LENT))
                return -1;
            loss += (v->flags & JF_LENT) && !(w->flags & JF_LENT);
            if (x && x != v->x)
                return -1;
            if ((w->flags & JF_FUN) && (!(v->flags & JF_FUN) || w->x != v->x))
                return -1;
            if ((w->flags & JF_FUN) != (v->flags & JF_FUN) && i != j->lo)
                loss += 16;
        } else if (v->type == T_CATCH && v->x == JIT_LAZY.x) {
            return -1;
        } else if ((v->flags & JF_FUN) && i != j->lo) {
            loss += 16; /* the number of arguments is known: worth a version */
        }
        if (v->type != t && !(IS_TEMP(i) && v->kind == K_MEM))
            loss += 16;
        else if (t == T_OBJ && v->x != x)
            loss++;
    }
    return n < s->n ? -1 : loss;
}

/* moves values to where the version for s has them, and jumps to it */
static void jit_go(Jit *j, const JVer *ver)
{
    const JSnap *s = ver->s;
    struct { int d, s, i; uint8_t x, load; } m[32];
    int i, k, n = 0, left, moved;
    static const JV zero;
    for (i = k = 0; i < j->total; i++) {
        while (k < s->n && s->e[k].slot < i)
            k++;
        if (j->v[i].kind != K_ALIAS || (k < s->n && s->e[k].slot == i && s->e[k].kind == K_ALIAS))
            continue;
        if (IS_TEMP(i))
            jit_own_copy(j, i, TRUE);
        else
            jit_lend(j, i);
    }
    for (i = k = 0; jit_each(j, &i); i++) {
        const JV *w = &zero;
        JV *v = &j->v[i];
        if (k < s->n && s->e[k].slot == i)
            w = &s->e[k++];
        if (w->kind == K_ALIAS || v->kind >= K_VIRT)
            continue;
        if (!(w->flags & JF_LENT))
            jit_unlend1(j, i);
        if (!(w->flags & JF_DIRTY) || (v->kind == K_MEM && !(w->flags & JF_FUN))) {
            jit_store(j, i);
        } else if ((w->flags & JF_TAG) && (v->flags & JF_DIRTY) && !(v->flags & JF_TAG)) {
            e_stim(j, 1, JR_F, -1, HOME(i) + 8, jt_tag[v->type]);
        }
        if (w->kind == K_REG) {
            m[n].i = i;
            m[n].d = w->reg;
            m[n].x = w->type == T_F64;
            m[n].load = v->kind != K_REG;
            m[n++].s = v->reg;
        }
    }
    for (left = n; left > 0; ) {
        moved = 0;
        for (i = 0; i < n; i++) {
            if (m[i].load || m[i].d < 0)
                continue;
            for (k = 0; k < n; k++) {
                if (k != i && !m[k].load && m[k].d >= 0 && m[k].x == m[i].x && m[k].s == m[i].d)
                    break;
            }
            if (k < n)
                continue;
            if (m[i].d != m[i].s) {
                if (m[i].x)
                    e_movaps(j, m[i].d, m[i].s);
                else
                    e_mov(j, 1, m[i].d, m[i].s);
            }
            m[i].d = -1;
            moved = 1;
        }
        if (moved)
            continue;
        for (i = 0; i < n && (m[i].load || m[i].d < 0); i++)
            ;
        if (i == n)
            break;
        /* a cycle */
        if (m[i].x)
            e_movaps(j, 0, m[i].s);
        else
            e_mov(j, 1, JR_X, m[i].s);
        m[i].s = m[i].x ? 0 : JR_X;
    }
    for (i = 0; i < n; i++) {
        JV *v = &j->v[m[i].i];
        if (!m[i].load)
            continue;
        if (v->kind == K_IMM && m[i].x) {
            e_movi(j, JR_X, j->dbl[v->x]);
            e_movq_xr(j, m[i].d, JR_X);
        } else if (v->kind == K_IMM) {
            e_movi(j, m[i].d, v->x);
        } else if (m[i].x) {
            e_movsd_load(j, m[i].d, JR_F, -1, HOME(m[i].i));
        } else {
            jit_mem_to(j, m[i].i, m[i].d);
        }
    }
    if (j->call && j->called == j->p - j->buf)
        e_call_to(j, j->call, ver->addr);
    e_jmp_to(j, ver->addr);
}

static void jit_virt(Jit *j, BOOL lent, BOOL done);
/* leaves machine code. Everything is in the frames, and nothing is lent. */
static void jit_exit(Jit *j, uint32_t pc, int why)
{
    jit_virt(j, FALSE, FALSE);
    e_ptr(j, JR_X, j->f->rf->code + pc);
    e_jmp_to(j, j->t_exit[why]);
}

static BOOL jit_bit(const uint8_t *m, uint32_t i) { return m[i >> 3] >> (i & 7) & 1; }

/* how many slots are not as in s. merge: they become so that a version for them fits the state of s too. */
static int jit_differs(Jit *j, const JSnap *s, BOOL merge)
{
    static const JV zero;
    int i, k, n = 0;
    const JV *w;
    JV *v, copy;
    /* copies first, as the slots that they are copies of can change */
    for (i = k = 0; merge && i < j->total; i++) {
        while (k < s->n && s->e[k].slot < i)
            k++;
        w = k < s->n && s->e[k].slot == i ? &s->e[k] : &zero;
        if (j->v[i].kind != K_ALIAS || (w->kind == K_ALIAS && w->x == j->v[i].x))
            continue;
        if (IS_TEMP(i))
            jit_own_copy(j, i, TRUE);
        else
            jit_lend(j, i);
    }
    for (i = k = 0; i < j->total; i++) {
        w = &zero;
        v = &j->v[i];
        if (k < s->n && s->e[k].slot == i)
            w = &s->e[k++];
        if (v->kind == K_ALIAS) {
            n += w->kind != K_ALIAS || w->x != v->x;
            continue;
        }
        if (w->kind == K_ALIAS) {
            int root = w->x, t = 0;
            while (t < s->n && s->e[t].slot != root)
                t++;
            copy = t < s->n ? s->e[t] : zero;
            copy.flags = (copy.flags & (JF_ARR | JF_FUN)) | JF_LENT;
            w = &copy;
        }
        if (v->type != w->type || (v->flags & JF_FUN) != (w->flags & JF_FUN) ||
            ((v->flags & JF_FUN) && v->x != w->x)) {
            if (v->type == T_UNK && !(v->flags & (JF_FUN | JF_LENT)))
                continue;
            n++;
            if (!merge)
                continue;
            jit_store(j, i);
            jit_settle1(j, i);
            jit_unlend1(j, i);
            if (v->kind == K_REG)
                (v->type == T_F64 ? j->xmap : j->gmap)[v->reg] = 0;
            *v = zero;
            continue;
        }
        if (!merge)
            continue;
        if (v->kind == K_IMM && v->type < T_NULL && (w->kind != K_IMM || w->x != v->x)) {
            (void)(v->type == T_F64 ? jit_x(j, i) : jit_g(j, i));
            j->pin = j->xpin = 0;
        }
        if (v->type == T_OBJ && !(v->flags & JF_FUN) && v->x != w->x && v->kind != K_IMM)
            v->x = 0;
        v->flags &= ~(JF_ARR & ~w->flags);
        if (!(w->flags & JF_LENT))
            jit_unlend1(j, i);
    }
    j->change++;
    return n;
}

static void jit_vsweep(Jit *j);
/* whether s has objects that are not made */
static BOOL jit_vsnap(const JSnap *s)
{
    int i;
    for (i = s->n - 1; i >= 0 && s->e[i].slot > JIT_SLOTS; i--) {
        if (s->e[i].slot < JIT_ALL)
            return TRUE;
    }
    return s->base && jit_vsnap(s->base);
}
/* Whether code for s can be for the frames as they are now: -1 no, 0 when one of them has its closure state only
   now, 1 yes */
static int jit_lazy_as(Jit *j, const JSnap *s)
{
    JFunc *f;
    int i, same = 1;
    for (f = j->f; f; f = f->up) {
        BOOL lazy = FALSE;
        if (!f->rf->var_ref_count)
            continue;
        for (i = 0; i < s->n && s->e[i].slot <= jit_lazy_slot(f); i++)
            lazy |= s->e[i].slot == jit_lazy_slot(f);
        if (jit_lazy(j, f) != lazy) {
            if (!lazy)
                return -1;
            same = 0;
        }
    }
    return same;
}
/* the start of the code at pc, a place that several ways reach, for the state now. TRUE when a
   version that is there already is used. */
#ifdef JIT_OPT
static BOOL opt_at(Jit *j, uint32_t pc);
#endif
static BOOL jit_version(Jit *j, uint32_t pc)
{
    JVer *w, *best = NULL, **head = &j->f->ver[pc % j->f->nver];
    int i, n, loss, l, versions;
    BOOL real = FALSE;
    jit_no_facts(j);
    jit_set_epoch(j, FALSE);
    jit_vsweep(j);
    jit_normal(j);
    for (i = 0; jit_each(j, &i); i++)
        j->v[i].n = 0;
#ifdef JIT_OPT
    if (jit_bit(j->f->rf->back, pc) && opt_at(j, pc))
        return TRUE;
#endif
 again:
    versions = j->f->hot || j->f->up ? JIT_VERSIONS : JIT_VERSIONS_COOL;
    for (w = *head, n = loss = 0; w; w = w->next) {
        if (w->pc != pc)
            continue;
        n++;
        l = jit_loss(j, w->s);
        if (l >= 0 && (!best || l < loss)) {
            best = w;
            loss = l;
        }
    }
    for (w = *head; w && !(w->pc == pc && !jit_vsnap(w->s) && jit_lazy_as(j, w->s) >= 0); w = w->next)
        ;
    if (n >= versions && !best && (j->nv > 1 || (!w && !real))) {
        real = TRUE;
        /* the ways meet with the real objects */
        jit_vall(j);
        jit_normal(j);
        goto again;
    }
    if (best && (loss < 16 || n >= versions)) {
        jit_go(j, best);
        return TRUE;
    }
    if (n >= versions + 3) {
        jit_flush(j);
        jit_unlend(j);
        jit_state(j, NULL);
    } else if (n >= versions) {
        /* one that fits the nearest of them too */
        for (w = *head; w; w = w->next) {
            if (w->pc == pc && !jit_vsnap(w->s) && jit_lazy_as(j, w->s) >= 0 && ((l = jit_differs(j, w->s, FALSE)) < loss || !best)) {
                best = w;
                loss = l;
            }
        }
        if (best && !jit_vsnap(best->s) && jit_lazy_as(j, best->s) >= 0) {
            jit_differs(j, best->s, TRUE);
        } else {
            jit_flush(j);
            jit_unlend(j);
            jit_state(j, NULL);
        }
    }
    w = jit_alloc(j, sizeof(*w));
    if (j->failed)
        return FALSE;
    w->f = j->f;
    w->made = j->made;
    j->made = w;
    w->next = *head;
    *head = w;
    w->pc = pc;
    w->addr = j->p - j->buf;
    w->s = jit_snap(j, FALSE);
    memset(j->kstr, 0, sizeof(j->kstr));
    if (!w->s->n && !j->f->up && !j->f->gen[pc])
        j->f->gen[pc] = w->addr;
    if ((pc == 0 && !j->f->up) || jit_bit(j->f->rf->back, pc)) {
        int c = jit_cold(j, C_POLL);
        j->cold[c].pc = pc;
        e_decm(j, JR_RT, offsetof(JSRuntime, poll_left));
        jit_jcc(j, CC_S, c);
        if (!j->f->up && !j->f->hot) {
            int32_t disp;
            int b = e_at(j, (uint8_t *)&j->f->left, &disp);
            e_decm(j, b, disp);
            c = jit_later(j, pc);
            j->cold[c].mode = 2;
            jit_jcc(j, CC_S, c);
        }
    }
    return FALSE;
}

#ifdef JIT_STATS
static void jit_named(Jit *j, JFunc *f);
#endif
/* A function with all that it calls in it takes long to compile, and most code does not run often enough for
   that. So a function is compiled alone at first, and counts its runs and the rounds of its loops. After
   JIT_HOT of them it is compiled again, with the functions it calls. The code that is there stays for who is
   in it, and goes to the new one at the next count. */
#ifndef JIT_HOT
#define JIT_HOT (JIT_TICKS ? 30000 : 3) /* few in the builds for tests */
#endif
static void jit_hot(JFunc *f)
{
    int i;
    for (i = 0; i < f->rf->code_len; i++)
        f->seen[i] |= f->made[i];
    f->hot = TRUE;
    f->any = FALSE;
    f->rf->any = 0;
    f->kids = NULL;
    f->inlined = 0;
    memset(f->ver, 0, f->nver * sizeof(f->ver[0]));
    memset(f->gen, 0, f->rf->code_len * sizeof(f->gen[0]));
    memset(f->made, 0, f->rf->code_len);
}

/* NULL when there is no memory */
static JFunc *jit_func_of(Jit *j, RVFunc *rf)
{
    JFunc *f = rf->jit;
    uint32_t nver = rf->code_len / 8 + 8;
    size_t size = sizeof(*f) + nver * sizeof(JVer *) + (size_t)rf->code_len * 7 + rf->code_len / 8 + 1;
    if (f)
        return f;
    f = jit_realloc(j, NULL, 0, size);
    if (!f)
        return NULL;
#ifdef JIT_STATS
    j->used_by[2] += size;
#endif
    memset(f, 0, size);
    f->size = size;
    f->rf = rf;
    f->left = JIT_HOT;
    JS_DupValueRT(j->rt, JS_MKPTR(JS_TAG_FUNCTION_BYTECODE, rf->b));
    f->ver = (JVer **)(f + 1);
    f->nver = nver;
    f->gen = (uint32_t *)(f->ver + nver);
    f->ops = (uint8_t *)(f->gen + rf->code_len);
    f->made = f->ops + rf->code_len;
    f->seen = f->made + rf->code_len;
    f->marks = f->seen + rf->code_len;
    memcpy(f->ops, rf->code, rf->code_len);
    f->next = j->funcs;
    j->funcs = f;
    rf->jit = f;
#ifdef JIT_STATS
    jit_named(j, f);
#endif
    return f;
}

/* ---- the memory for code ---- */

/* code goes to the block n now, whose first bytes are used */
static void jit_use_block(Jit *j, int n, uint32_t used)
{
    uint8_t *b = j->block[n];
    j->in = n;
    j->p = b + used;
    j->end = j->cold_p = b + JIT_BLOCK_COLD;
    j->cold_end = b + JIT_BLOCK;
}
/* p goes to the next block. FALSE when there is none. */
static BOOL jit_next_block(Jit *j)
{
    if (j->nuse == j->nblock) {
        uint8_t *b = NULL;
        if (j->nblock < JIT_BLOCKS && !jit_fault())
            b = (uint8_t *)(uintptr_t)host(HOST_CODE_MEMORY, JIT_BLOCK, 0, 0, 0);
        /* a block that jumps do not reach is not used */
        if (!b || b - j->buf > JR_REACH || j->buf - b > JR_REACH)
            return FALSE;
        j->block[j->nblock++] = b;
    }
    jit_use_block(j, j->nuse++, 0);
    return TRUE;
}
/* code of a function that is hot, or not, comes next */
static void jit_side(Jit *j, BOOL hot)
{
    int in = j->in;
    uint8_t *p = j->p, *end = j->end, *cold_p = j->cold_p, *cold_end = j->cold_end;
    if (j->side == hot)
        return;
    if (j->other.in >= 0) {
        j->in = j->other.in;
        j->p = j->other.p;
        j->end = j->other.end;
        j->cold_p = j->other.cold_p;
        j->cold_end = j->other.cold_end;
    } else if (j->nuse == 1 || !jit_next_block(j)) {
        /* a small program, or no memory */
        return;
    }
    j->other.in = in;
    j->other.p = p;
    j->other.end = end;
    j->other.cold_p = cold_p;
    j->other.cold_end = cold_end;
    j->side = hot;
}

/* room for more entries after the first n of the cap in p. FALSE when there is no memory. */
static BOOL jit_more(Jit *j, void **p, int *cap, int n, int more, size_t size)
{
    int c = *cap ? 2 * *cap : 2 * more;
    void *q;
    if (*cap - n >= more)
        return TRUE;
    q = jit_realloc(j, *p, size * *cap, size * c);
    if (!q)
        return FALSE;
    *p = q;
    *cap = c;
    return TRUE;
}

/* before a compilation: room for what it makes. FALSE when there is none. */
static BOOL jit_ready(Jit *j)
{
    j->failed = FALSE;
    j->made = NULL;
    j->onew = NULL;
    j->ogen = NULL;
    /* one that failed can have left it */
    j->parked = NULL;
    if (jit_fault())
        return FALSE;
    if ((j->end - j->p < JIT_ROOM || j->cold_end - j->cold_p < JIT_ROOM) && !jit_next_block(j)) {
        j->full = TRUE;
        return FALSE;
    }
    return jit_more(j, (void **)&j->pins, &j->cpin, j->npin, 4 * JIT_PINS, sizeof(JSValue)) &&
           jit_more(j, (void **)&j->stubs, &j->cstub, j->nstub, JIT_COLD, sizeof(JStub)) &&
           jit_more(j, (void **)&j->sites, &j->csite, j->nsite, 2 * JIT_COLD, sizeof(JSite)) &&
           jit_more(j, (void **)&j->dbl, &j->cdbl, j->ndbl, JIT_COLD, sizeof(uint64_t));
}

#ifdef JIT_OPT
static void opt_undo(Jit *j);
#endif
/* throws away what was made since j had these values */
static void jit_undo(Jit *j, uint8_t *p, uint32_t nstub, int nsite, int npin)
{
    JVer *w;
    for (w = j->made; w; w = w->made) {
        w->f->ver[w->pc % w->f->nver] = w->next;
        if (!w->f->up && w->f->gen[w->pc] == w->addr)
            w->f->gen[w->pc] = 0;
    }
    j->made = NULL;
#ifdef JIT_OPT
    opt_undo(j);
#endif
    j->p = p;
    j->nstub = nstub;
    j->nsite = nsite;
    j->nvkind = j->nvkind0;
    jit_unpin(j, npin);
#ifdef JIT_STATS
    j->gave_up++;
#endif
}

static void jit_hosted_free(Jit *j);
/* throws everything away. No machine code runs. */
static void jit_reset(Jit *j)
{
    JFunc *f, *next;
    void *p, *q;
    uint32_t i;
    for (f = j->funcs; f; f = f->next) {
        for (i = 0; i < (uint32_t)f->rf->code_len; i++) {
            if (jit_bit(f->marks, i) && f->rf->code[i] == RV_JIT)
                f->rf->code[i] = f->ops[i];
        }
        f->rf->jit = NULL;
        f->rf->any = 0;
    }
    for (f = j->funcs, j->funcs = NULL; f; f = next) {
        next = f->next;
        JS_FreeValueRT(j->rt, JS_MKPTR(JS_TAG_FUNCTION_BYTECODE, f->rf->b));
        jit_mfree(j, f, f->size);
    }
    jit_unpin(j, 0);
    jit_hosted_free(j);
    for (p = j->chunks; p; p = q) {
        q = *(void **)p;
        jit_mfree(j, p, 65536 + 8);
    }
    j->chunks = NULL;
    j->arena_left = 0;
    j->nstub = 0;
    j->nsite = 0;
    j->ndbl = 0;
    j->nvkind = 0;
    jit_use_block(j, 0, j->used);
    j->nuse = 1;
    j->side = FALSE;
    j->other.in = -1;
    j->full = j->grown = FALSE;
#ifdef JIT_STATS
    j->resets++;
#endif
}
#include "regvm-jit-weak.h"
#include "regvm-jit-ops.h"

static void jit_free(JSRuntime *rt)
{
    Jit *j = rt->jit;
    rt->jit_ticks = INT32_MAX;
    if (!j)
        return;
    jit_reset(j);
    for (int i = 0; i < JIT_TAGS; i++)
        JS_FreeAtomRT(rt, j->tags[i]);
    rt->jit = NULL;
    jit_mfree(j, j->pins, sizeof(JSValue) * j->cpin);
    jit_mfree(j, j->stubs, sizeof(JStub) * j->cstub);
    jit_mfree(j, j->sites, sizeof(JSite) * j->csite);
    jit_mfree(j, j->dbl, sizeof(uint64_t) * j->cdbl);
#ifdef JIT_STATS
    if (j->data)
        abort();
#endif
    __builtin_free(j);
}

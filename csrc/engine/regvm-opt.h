/* qjs: the second tier of the JIT, for loops that are really hot. Included by regvm-jit-ops.h.

   The first tier compiles one path after the other and has no view of a loop: each round checks types, shapes
   and bounds again, and the values go through the registers that are free. This one compiles a whole loop, with
   the loops in it, from the register code to SSA form, moves what does not change out of it, and gives
   registers to all of it at once.

   It starts at a label that a back edge reaches, in a function that is hot (jit_version calls opt_at), so the
   middle of a running loop is a start like any other. What it does not know makes it refuse the loop, which
   stays in the first tier then, as do the loops around it that it refuses.

   The types of the slots are those of Jit.v at the start. The type of a load is the one of the value that is in the
   heap now: each value of the SSA form has a sample. All that is assumed is checked by instructions of their
   own, which common subexpressions and the way out of a loop work on as on any other. Nothing in such a loop
   frees anything or runs other code, so objects need no references in it.

   A check has the slots that are not as at the start of the loop (OSnap). When it fails they get their values with
   jit_assign, and the first tier goes on at that instruction, with values in registers, in a normal stub.
   When such a stub is reached for the first time its reason is noted (opt_fb), and the loop is compiled again
   at its next round. */

#define OPT_INS 3000
#define OPT_BBS 200
#define OPT_IBS 300
#define OPT_SLOTS 320
#define OPT_LOOPS 24
#define OPT_SNAPS 1200
#define OPT_SNAP_E 24000
#define OPT_EDGES 700
#define OPT_PINS 6000
#define OPT_EXITS 260
#define OPT_SITES 2400
#define OPT_TRIES 8  /* compilations of one loop */
#define OPT_STATES 3 /* of them that are alive, for different types at the start */

static JSValue js_typed_array_get_length(JSContext *ctx, JSValueConst this_val);
static JSValue js_math_imul(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv);

/* JR_X, JR_Y and JR_TAG and the double registers 0 and 1 hold no value */
#define OR_GPRS (JR_GPRS & ~(1u << JR_TAG))
#define OR_XMMS JR_XMMS

#define T_PTR 9 /* an address, in a general register */
#define T_ON 10 /* an object, or null as the address 0 */
#define T_IS_ON(t) ((t) == T_OBJ || (t) == T_NULL || (t) == T_ON)

/* what was seen at an instruction that failed */
#define FB_DBL 1     /* a number that is no int */
#define FB_BAD 2     /* something that this does not do */
#define FB_REACH 4   /* a path that was thought to be never taken */
#define FB_MANY 8    /* of a load: neither an object nor null */
#define FB_NOHOIST 8 /* of the head of a loop: checks stay where they are */
#define FB_OOB 16    /* an index that is not inside */
#define FB_GIVE_UP 32
#define FB_REF 64    /* a store over an object */
#define FB_NOBND 128 /* of the head of a loop: its indexes are checked in the loop */

enum {
    O_NOP, O_KI, O_KD, O_KU, O_KO, O_KP, O_SLOT, O_PHI, /* KO: an object, KP: an address */
    O_ADD, O_SUB, O_MUL, O_AND, O_OR, O_XOR, O_SHL, O_SHR, O_SAR, O_NEG, O_NOT, O_IMOD, O_POS,
    O_MIN, O_MAX, O_ABS,
    O_I2D, O_U2D, O_D2I, O_TOI32,
    O_FADD, O_FSUB, O_FMUL, O_FDIV, O_FNEG, O_FABS, O_FSQRT, O_FRND,
    O_ICMP, O_FCMP, O_BNOT, O_TRUTH,
    O_GSHAPE, O_GCLASS, O_GID, O_GEPOCH, O_GBOUND, O_GWIDE,
    O_LDLEN, O_LDPTR, O_LDPROPS, O_VARP, O_STRH, O_STRL, O_LDCH,
    O_NN,   /* a T_ON that is an object */
    O_LDV, O_LDN, O_STV, O_STN, O_CALL,
    O_STR,  /* a store of any value over any other one */
    O_PUSH  /* c goes to the end of the array a, or to its index b, which is not behind the end */
};

/* classes of memory for loads, by what can change them */
enum { OM_EL, OM_TA, OM_PROP, OM_VAR, OM_REF, OM_ARR, OM_N }; /* REF: loads of objects, ARR: the length and
                                                                  the place of the elements of arrays */

typedef struct OI {
    uint8_t op, t, fb, flag; /* flag: OI_* */
    int16_t a, b, c, snap;
    int16_t next, bb, chain;
    uint16_t uses;
    int ver;
    uint32_t fbpc;
    int64_t imm;
    int64_t lo, hi;          /* of an int */
    int64_t lo0, hi0;
    JSValue h;               /* a sample, when hk */
    uint8_t hk, live, fused, keep;
} OI;
#define OI_WRAP 1  /* an overflow does not matter */
#define OI_NZ 2    /* -0 cannot be or does not matter */
#define OI_CLAMP 4
#define OI_LOOSE 8 /* the number can be another one: with more bits than the int has, or -0 for 0 */

typedef struct OSnap { uint32_t pc; int start, n; uint8_t poll, inside; } OSnap;
typedef struct OLoopB { /* a loop in the code */
    int hbb, parent, depth, hib, pib, psnap, hsnap;
    uint32_t pc;
    uint64_t body[(OPT_BBS + 63) / 64];
    uint64_t defs[(OPT_SLOTS + 63) / 64];
    uint8_t kills;
    /* when it counts: it goes on while x rel n at the end of the block cb, which is the head or the only way
       back to it. x is the phi iv + off, which changes by step. lim: where on the stack a limit is that is not
       behind n. */
    uint8_t counted, rel;
    int cb, x, n, iv, off, step, lim, site;
} OLoopB;
/* the rounds of such a loop until polls are counted again: less than QJS_POLL_INTERVAL */
#define OPT_STRIDE 1000
typedef struct OBB { /* a block of the register code */
    uint32_t pc, last, end;
    int s[2], ns;
    int loop, ib;
    uint8_t in, seen, done;
} OBB;
typedef struct OIB { /* a block of instructions */
    int first, last;
    int loop, idom, bb;
    int cond, t, f;      /* a block, or ~ a snapshot for the way out. t is taken when cond is not 0. */
    int ver[OM_N];
    uint8_t made, head;  /* head: of a loop */
    uint32_t addr;
    int site;            /* jumps to it that are not set yet */
    int start, end;      /* positions */
} OIB;

typedef struct OLoop {  /* a compiled loop */
    struct OLoop *next;
    struct OInfo *info;
    JVer v;
    uint32_t again;     /* the stub that compiles it again */
    int32_t budget;
    uint8_t dead;
} OLoop;
typedef struct OInfo {  /* the head of a loop in a function */
    struct OInfo *next;
    OLoop *loops;
    uint32_t pc;
    uint8_t tries, refused, waits;
} OInfo;
typedef struct OExit {
    OLoop *l;
    const RVFunc *rf;
    uint32_t pc;
    uint8_t fb;
    BOOL start;                 /* back to the start of the loop, with nothing done */
} OExit;

/* A function of the loop: the first is the one that has it, the others are called in it and go on in its code.
   Their register code follows each other in Opt.ops, so that one pc tells the function too, and their slots are
   where a call has them. A call of such a function is a jump to its start, a return one to behind the call. */
#define OPT_FRAMES 16
#define OPT_INLINED 4000 /* register code of them */
typedef struct OFrame {
    JFunc *f;                   /* for the ways out: the one of the first tier for this call */
    const uint8_t *seen, *made; /* what the first tier has compiled, NULL: not known */
    JSObject *func;
    int up;
    uint32_t pc, len, call;     /* its place in Opt.ops, and the call */
    int win, argc, res;         /* the first slot of the call */
    BOOL this;
    BOOL catches;               /* it has a try: what throws can go on with all locals */
    int lo, base, top;
    uint8_t tmp[OPT_SLOTS];     /* 1 a temp, 2 a slot with no value of the program */
} OFrame;

typedef struct OD { /* an instruction of the register code */
    int len, nu, u[6], from, to, nd, d[6];
    int32_t jump;
    int gone, gone_to; /* slots that have other values or none after it */
    uint8_t keep; /* operands that stay when they are temps, by their bits */
    uint8_t fall, all, odd; /* all: it can read everything. odd: nothing is known of the ways in the function */
} OD;

typedef struct Opt {
    Jit *j;
    JFunc *f;
    JSObject *func;
    uint8_t *ops;
    uint32_t len;
    OFrame fr[OPT_FRAMES];
    int nfr, now;        /* the one of the last pc that was asked for */
    int room;            /* a slot + 1: the stack must have room from there on */
    BOOL replan;         /* there is a new function */
    uint32_t h;          /* the pc of the start */
    int ns, words;       /* slots from the function on */
    BOOL odd;            /* all locals are always read */
    BOOL sure;           /* opt_liveness has only the temps that are surely alive */
    uint64_t old[(OPT_SLOTS + 63) / 64]; /* the temps that are alive at the start */
    const char *bad;
    uint32_t bad_pc;
    uint8_t *mark;
    int nbb, nloop, nib, ni, nsnap, nsnap_e, nedge, npin, nver, nshape;
    int rpo[OPT_BBS], nrpo;
    OBB bb[OPT_BBS];
    OLoopB loop[OPT_LOOPS];
    OIB ib[OPT_IBS];
    OI i[OPT_INS];
    int16_t hash[512];
    OSnap snap[OPT_SNAPS];
    struct { int16_t slot, v; uint8_t old; } se[OPT_SNAP_E]; /* old: a temp with a value from before the loop */
    struct { int16_t from, to; } edge[OPT_EDGES];
    int16_t pin[OPT_PINS];
    uint8_t etype[OPT_SLOTS], need[OPT_SLOTS], conv[OPT_SLOTS];
    int16_t orig[OPT_SLOTS], st[OPT_SLOTS];
    uint8_t wide[OPT_LOOPS][OPT_SLOTS];
    int16_t rep[OPT_INS];
    int cur, cur_snap, loop_now;
    uint32_t pc;
    int ver[OM_N];
    BOOL again;
    /* registers */
    int8_t reg[OPT_INS];   /* -1 none, 32 on the stack */
    int16_t spill[OPT_INS];
    int from[OPT_INS], to[OPT_INS];
    float weight[OPT_INS];
    int nspill, nloose;  /* slots of the stack, and the ones for numbers that a way out makes again */
    /* code */
    struct { int snap, site, undo, ua, ub; uint32_t fbpc; uint8_t fb; } ex[OPT_EXITS];
    int nex, nsite;
    struct { uint32_t at; int next; } site[OPT_SITES];
    struct { uint32_t at, back; int i, pos; int8_t base, index, r; } slow[300];
    int nslow;
    struct { uint32_t at; int from, to; } tramp[64];
    int ntramp;
    OLoop *l;
    uint32_t cold;       /* where its code that is rarely used starts */
    uint32_t pcs[4001];
    int16_t work[OPT_INS], list[OPT_INS];
    uint64_t *live;      /* of blocks: words of slots */
    uint64_t *vlive;     /* of blocks: words of values */
    int16_t *est;        /* the slots at the end of blocks */
} Opt;

#define OB_SET(m, i) ((m)[(i) >> 6] |= 1ull << ((i) & 63))
#define OB_CLR(m, i) ((m)[(i) >> 6] &= ~(1ull << ((i) & 63)))
#define OB_GET(m, i) ((m)[(i) >> 6] >> ((i) & 63) & 1)

static int opt_refuse(Opt *o, const char *why)
{
    if (!o->bad) {
        o->bad = why;
        o->bad_pc = o->pc;
    }
    return 0;
}

/* ---- what is noted of instructions ---- */

static uint8_t *opt_fb(Jit *j, const RVFunc *rf, uint32_t pc)
{
    uint32_t h = (((uint32_t)(uintptr_t)rf >> 4) + pc) * 0x9e3779b1;
    return &j->ofb[h >> 20];
}
/* the function of pc */
static OFrame *opt_fr(Opt *o, uint32_t pc)
{
    OFrame *f = &o->fr[o->now];
    if (pc - f->pc >= f->len) {
        for (o->now = o->nfr - 1; pc < o->fr[o->now].pc; o->now--)
            ;
        f = &o->fr[o->now];
    }
    return f;
}
static uint8_t *opt_fbp(Opt *o, uint32_t pc)
{
    const OFrame *f = opt_fr(o, pc);
    return opt_fb(o->j, f->f->rf, pc - f->pc);
}
#define OFB(pc) (*opt_fbp(o, pc))
/* the function that the call at pc goes on in, or NULL */
static OFrame *opt_callee(Opt *o, uint32_t pc)
{
    int i;
    for (i = 1; i < o->nfr; i++) {
        if (o->fr[i].call == pc)
            return &o->fr[i];
    }
    return NULL;
}

static BOOL opt_catches(const RVFunc *rf)
{
    const uint8_t *bc = rf->b->byte_code_buf;
    int i;
    for (i = 0; i < rf->b->byte_code_len; i += short_opcode_info(bc[i]).size) {
        if (bc[i] == OP_catch)
            return TRUE;
    }
    return FALSE;
}

/* ---- the register code ---- */

static void opt_decode(Opt *o, uint32_t pc, OD *d)
{
    const uint8_t *ip = o->ops + pc + 1;
    const OFrame *fr = opt_fr(o, pc), *to;
    int op = ip[-1], n, base = fr->base;
#define SL(n) ((int8_t)ip[n] + base)
#define SW(n) ((int16_t)get_u16(ip + (n)) + base)
#define U(s) (d->u[d->nu++] = (s))
#define D(s) (d->d[d->nd++] = (s))
    memset(d, 0, sizeof(*d));
    d->jump = -1;
    d->fall = 1;
    switch (op) {
    case RV_MOV: case RV_MOVL: case RV_SETL: case RV_MOVT: case RV_TMOV: case RV_TYPEOF:
    case RV_NOT: case RV_NEG: case RV_PLUS: case RV_INC: case RV_DEC: case RV_LNOT:
    case RV_GETLC: case RV_GETLCT: case RV_TOPK: case RV_ARGLEN:
        D(SL(0)); U(SL(1)); d->len = 3; break;
    case RV_PUTLC: case RV_PUTLCI:
        U(SL(0)); D(SL(0)); U(SL(1)); d->len = 3; break;
    case RV_LOADK: case RV_LOADKL: case RV_LOADKR: case RV_LOADKRL:
        D(SL(0)); d->len = 3; break;
    case RV_MOVW: case RV_SETLW: D(SW(0)); U(SW(2)); d->len = 5; break;
    case RV_LOADKW: D(SW(0)); d->len = 7; break;
    case RV_CHKLW: U(SW(0)); d->len = 4; break;
    case RV_SETUNI: D(SL(0)); d->len = 2; break;
    case RV_ADD: case RV_ADDL: case RV_SUB: case RV_SUBL: case RV_MUL: case RV_DIV: case RV_MOD: case RV_AND:
    case RV_OR: case RV_XOR: case RV_SHL: case RV_SAR: case RV_SHR: case RV_POW:
    case RV_LT: case RV_LTE: case RV_GT: case RV_GTE: case RV_EQ: case RV_NE: case RV_SEQ: case RV_SNE:
    case RV_IN: case RV_INSTOF: case RV_GETEL: case RV_GETELT:
        D(SL(0)); U(SL(1)); U(SL(2)); d->len = 4; break;
    case RV_ADDK: case RV_ADDKL: case RV_SUBK: case RV_SUBKL: case RV_MULK: case RV_DIVK: case RV_MODK:
    case RV_ANDK: case RV_ORK: case RV_XORK: case RV_SHLK: case RV_SARK: case RV_SHRK: case RV_POWK:
    case RV_LTK: case RV_LTEK: case RV_GTK: case RV_GTEK: case RV_EQK: case RV_NEK: case RV_SEQK: case RV_SNEK:
    case RV_GETELK: case RV_GETELKT: case RV_ISX:
        D(SL(0)); U(SL(1)); d->len = 4; break;
    case RV_KADD: case RV_KSUB: case RV_KSHL: case RV_INK:
        D(SL(0)); U(SL(2)); d->len = 4; break;
    case RV_POSTINC: case RV_POSTDEC: D(SL(0)); D(SL(0) + 1); U(SL(1)); d->len = 3; break;
    case RV_ADDLOC: D(SL(0)); U(SL(0)); U(SL(1)); d->len = 3; break;
    case RV_ADDLOCK: D(SL(0)); U(SL(0)); d->len = 3; break;
    case RV_GETF: case RV_GETFL: case RV_GETFT: D(SL(0)); U(SL(1)); d->len = 15; break;
    case RV_PUTF:
        U(SL(0));
        if (!(ip[2] & RV_PUT_VAL_K))
            U(SL(1));
        d->len = 32;
        break;
    case RV_GETVR: case RV_GETVRL: case RV_GETVAR: case RV_GETVARU: case RV_GETVRC:
        D(SL(0)); d->len = 4; break;
    case RV_PUTVR: case RV_SETVR: case RV_PUTVAR: case RV_PUTVARI: case RV_PUTVRC:
        U(SL(0)); d->len = 4; break;
    case RV_SETVRK: d->len = 4; break;
    case RV_ADDVR: case RV_ADDVRC: U(SL(0)); U(SL(1)); d->len = 5; break;
    case RV_GETEL3: D(SL(0)); D(SL(2)); U(SL(1)); U(SL(2)); d->len = 4; break;
    case RV_ARGGET: D(SL(0)); U(SL(1)); U(SL(2)); d->len = 4; break;
    case RV_PUTEL: U(SL(0)); U(SL(1)); U(SL(2)); d->len = 4; break;
    case RV_JF: case RV_JT: case RV_JFN: case RV_JTN: case RV_JFND: case RV_JTND:
        U(SL(0)); d->len = 4; d->jump = (int16_t)get_u16(ip + 1); break;
    case RV_GOTO: d->len = 3; d->jump = (int16_t)get_u16(ip); d->fall = 0; break;
    case RV_JMPW: d->len = 5; d->jump = (int32_t)get_u32(ip); d->fall = 0; break;
    case RV_POLL: d->len = 1; break;
    case RV_JLTF: case RV_JLTT: case RV_JLTEF: case RV_JLTET: case RV_JGTF: case RV_JGTT: case RV_JGTEF:
    case RV_JGTET: case RV_JEQF: case RV_JEQT: case RV_JSEQF: case RV_JSEQT:
        U(SL(0)); U(SL(1)); d->len = 5; d->jump = (int16_t)get_u16(ip + 2); break;
    case RV_JLTKF: case RV_JLTKT: case RV_JLTEKF: case RV_JLTEKT: case RV_JGTKF: case RV_JGTKT: case RV_JGTEKF:
    case RV_JGTEKT: case RV_JEQKF: case RV_JEQKT: case RV_JSEQKF: case RV_JSEQKT: case RV_JISF: case RV_JIST:
        U(SL(0)); d->len = 5; d->jump = (int16_t)get_u16(ip + 2); break;
    case RV_JSEQVF: U(SL(0)); d->len = 6; d->jump = (int16_t)get_u16(ip + 3); break;
    case RV_TYPEIS: D(SL(0)); U(SL(1)); d->len = 7; break;
    case RV_JTYPEF: case RV_JTYPET: U(SL(0)); d->len = 8; d->jump = (int16_t)get_u16(ip + 5); break;
    case RV_FREE: U(SL(0)); d->len = 2; break;
    case RV_RET: case RV_RETL: U(SL(0)); d->len = 2; d->fall = 0; break;
    case RV_RETK: d->len = 2; d->fall = 0; break;
    case RV_RETU: d->len = 1; d->fall = 0; break;
    case RV_RETN ... RV_OP_COUNT - 1:
        n = (op - RV_RETN) / (RV_RETN_MAX + 1);
        if (n < 2)
            U(SL(0));
        d->len = n == 3 ? 1 : 2;
        d->fall = 0;
        break;
    case RV_CALL: case RV_CALLD: d->from = SL(0); d->to = SL(0) + ip[1] + 1; D(SL(0)); d->len = 3; break;
    case RV_CALLM: case RV_CALLMD:
        d->from = SL(0) - 1; d->to = SL(0) + ip[1] + 1; D(SL(0) - 1); d->len = 3; break;
    case RV_CALLML: case RV_CALLMLD:
        U(SL(0)); d->from = SL(1); d->to = SL(1) + ip[2] + 1; D(SL(1) - 1); d->len = 4; break;
    case RV_CALLS: case RV_CALLSD:
        d->len = 4 + ip[2];
        if (ip[2] > 5) {
            d->all = 1;
            break;
        }
        d->from = SL(0);
        d->to = SL(0) + ip[1] + 1 - ip[2];
        for (n = 0; n < ip[2]; n++) {
            U(SL(3 + n));
            D(SL(0) + ip[1] - n);
        }
        D(SL(0));
        break;
    case RV_NEW: d->all = 1; d->len = 3; break;
    case RV_CRES: d->all = 1; d->len = 2; break;
    case RV_OBJ: D(SL(0)); d->len = 2; break;
    case RV_W_OBJECT_LIT: case RV_W_SET_NAME: d->all = 1; d->len = 6; break;
    case RV_DEFF: case RV_DEFFK: case RV_COPYR: d->all = 1; d->len = 7; break;
    case RV_DEFM: d->all = 1; d->len = 8; break;
    case RV_DEFEL: case RV_REGEXP: case RV_COPYS: case RV_W_APPLY: case RV_W_GEN: case RV_W_ARRAY_FROM:
    case RV_FCLOS: case RV_CALLMA: case RV_CALLR: case RV_CALLV:
        d->all = 1; d->len = 4; break;
    case RV_GETELE: case RV_GETELET: case RV_ARGS: d->all = 1; d->len = 5; break;
    case RV_DNEXT: case RV_W_FOR_OF_NEXT: case RV_SWAP: case RV_INITCTOR: case RV_W_COPY_DATA_PROPERTIES:
    case RV_CLOSE: case RV_CHKRET: case RV_ARGMAT:
        d->all = 1; d->len = 3; break;
    case RV_DSTART: case RV_W_ITERATOR_CLOSE: case RV_W_TO_OBJECT: case RV_W_FOR_IN_START:
    case RV_W_FOR_IN_NEXT: case RV_W_FOR_OF_START: case RV_W_DELETE: case RV_W_APPEND: case RV_CHKCTOR:
    case RV_CLW:
        d->all = 1; d->len = 2; break;
    case RV_THISC: D(SL(0)); U(base - fr->f->rf->var_count - 1); d->len = 2; break;
    case RV_CLINIT: d->all = 1; d->len = 1; break;
    case RV_FINEXT: d->all = 1; d->len = 4; d->jump = (int16_t)get_u16(ip + 1); break;
    case RV_OLD: d->all = 1; d->len = ip[0] + 1; break;
    case RV_THROW: d->all = 1; d->len = 2; d->fall = 0; break;
    case RV_THROWE: d->all = 1; d->len = 6; d->fall = 0; break;
    case RV_RETCT: case RV_RETCL: case RV_RETCK: d->all = 1; d->len = 2; d->fall = 0; break;
    case RV_RETCU: d->all = 1; d->len = 1; d->fall = 0; break;
    default: /* CASES, CATCH, GOSUB, GORET, WITH, SUSP */
        d->all = d->odd = 1;
        d->fall = 0;
        d->len = 1;
    }
    switch (op) {
    case RV_MOV: case RV_MOVL: case RV_MOVW: case RV_GETLC: case RV_GETLCT: case RV_GETF: case RV_GETFL:
    case RV_GETEL: case RV_GETELK: case RV_JFN: case RV_JTN: case RV_JFND: case RV_JTND:
    case RV_CALLML: case RV_CALLMLD:
        d->keep = 1; break;
    case RV_GETEL3: d->keep = 3; break;
    case RV_PUTF: d->keep = (ip[2] & RV_PUT_OBJ_TEMP ? 0 : 1) | (ip[2] & RV_PUT_VAL_TEMP ? 0 : 2); break;
    case RV_CALLS: case RV_CALLSD: d->keep = 0xff; break;
    }
    /* no instruction is so short that it jumps by -1 */
    if (d->jump != -1)
        d->jump += pc + d->len;
    if (o->nfr > 1 && (op == RV_CALL || op == RV_CALLD || op == RV_CALLM || op == RV_CALLMD || op == RV_CALLML ||
        op == RV_CALLMLD || op == RV_CALLS || op == RV_CALLSD) && (to = opt_callee(o, pc))) {
        d->gone = to->win;
        d->gone_to = to->top;
        d->nd = 0;
        d->fall = 0;
        d->jump = to->pc;
    }
    if (fr->up >= 0 && ((op >= RV_RET && op <= RV_RETU) || op >= RV_RETN)) {
        OD c;
        d->gone = fr->win;
        d->gone_to = fr->top;
        if (fr->res >= 0)
            D(fr->res);
        opt_decode(o, fr->call, &c);
        d->jump = fr->call + c.len;
    }
#undef U
#undef D
}

static BOOL opt_bit(const uint64_t *m, int i) { return OB_GET(m, i); }

/* the blocks from the start of the loop on, by what can be reached */
static BOOL opt_blocks(Opt *o)
{
    uint32_t stack[OPT_BBS * 2], n = 0, pc, len = o->len;
    int i, k, total = 0;
    OD d;
    o->mark[o->h] = 2;
    stack[n++] = o->h;
    while (n) {
        pc = stack[--n];
        while (!(o->mark[pc] & 1)) {
            const OFrame *fr = opt_fr(o, pc);
            uint32_t end = fr->pc + fr->len;
            o->mark[pc] |= 1;
            if (++total > 4000)
                return opt_refuse(o, "long"), FALSE;
            opt_decode(o, pc, &d);
            if (d.odd) {
                o->odd = TRUE;
                break;
            }
            if (d.jump >= 0) {
                if ((uint32_t)d.jump >= len)
                    return opt_refuse(o, "jump"), FALSE;
                if (!(o->mark[d.jump] & 2)) {
                    o->mark[d.jump] |= 2;
                    if (n == countof(stack))
                        return opt_refuse(o, "many jumps"), FALSE;
                    stack[n++] = d.jump;
                }
                if (d.fall)
                    o->mark[pc + d.len] |= 2;
            }
            if (!d.fall)
                break;
            pc += d.len;
            if (pc >= end)
                return opt_refuse(o, "end"), FALSE;
        }
    }
    for (pc = 0; pc < len; pc++) {
        OBB *b;
        if ((o->mark[pc] & 3) != 3)
            continue;
        if (o->nbb == OPT_BBS)
            return opt_refuse(o, "many blocks"), FALSE;
        b = &o->bb[o->nbb];
        memset(b, 0, sizeof(*b));
        b->pc = b->end = pc;
        b->s[0] = b->s[1] = b->loop = -1;
        o->nbb++;
        for (;;) {
            opt_decode(o, b->end, &d);
            b->last = b->end;
            b->end += d.len;
            if (!d.fall || d.jump >= 0 || (o->mark[b->end] & 2))
                break;
        }
    }
    for (i = 0; i < o->nbb; i++) {
        OBB *b = &o->bb[i];
        opt_decode(o, b->last, &d);
        b->ns = 0;
        if (d.fall)
            b->s[b->ns++] = b->end;
        if (d.jump >= 0 && !(d.fall && d.jump == (int)b->end))
            b->s[b->ns++] = d.jump;
    }
    for (i = 0; i < o->nbb; i++) {
        for (k = 0; k < o->bb[i].ns; k++) {
            int lo = 0, hi = o->nbb - 1;
            while (lo < hi) {
                int m = (lo + hi) / 2;
                if ((int)o->bb[m].pc < o->bb[i].s[k])
                    lo = m + 1;
                else
                    hi = m;
            }
            if ((int)o->bb[lo].pc != o->bb[i].s[k])
                return opt_refuse(o, "block"), FALSE;
            o->bb[i].s[k] = lo;
        }
    }
    return TRUE;
}
static int opt_bb_at(Opt *o, uint32_t pc)
{
    int i;
    for (i = 0; i < o->nbb; i++) {
        if (o->bb[i].pc == pc)
            return i;
    }
    return -1;
}

/* live: after the instruction at pc, and then before it. An instruction of which little is known reads all
   locals. It can read temps too: these are alive from where they are written on, until an instruction takes
   them (Opt.st). */
static void opt_live1(Opt *o, uint32_t pc, uint64_t *live, OD *d)
{
    const OFrame *fr;
    int i;
    opt_decode(o, pc, d);
    for (i = 0; i < d->nd; i++) {
        if (d->d[i] >= 0 && d->d[i] < o->ns)
            OB_CLR(live, d->d[i]);
    }
    for (i = d->gone; i < d->gone_to; i++)
        OB_CLR(live, i);
    if (d->all && o->sure) {
        /* it can be what writes a temp that is read after it */
        for (fr = opt_fr(o, pc), i = fr->base; i < o->ns; i++)
            OB_CLR(live, i);
    }
    if (d->all) {
        for (fr = opt_fr(o, pc), i = fr->lo; i < fr->base; i++)
            OB_SET(live, i);
    }
    for (i = 0; i < d->nu; i++)
        OB_SET(live, d->u[i]);
    for (i = d->from; i < d->to; i++)
        OB_SET(live, i);
    for (fr = opt_fr(o, pc);; fr = &o->fr[fr->up]) {
        if (fr->catches || o->odd || (fr->up < 0 && fr->f->rf->var_ref_count)) {
            for (i = fr->lo; i < fr->base; i++)
                OB_SET(live, i);
        }
        if (fr->up < 0)
            break;
    }
}
static void opt_live_out(Opt *o, int b, uint64_t *live)
{
    int i, k;
    memset(live, 0, 8 * o->words);
    for (k = 0; k < o->bb[b].ns; k++) {
        for (i = 0; i < o->words; i++)
            live[i] |= o->live[o->bb[b].s[k] * o->words + i];
    }
}
static void opt_pcs(Opt *o, int b, uint32_t *pcs, int *n)
{
    uint32_t pc;
    OD d;
    for (*n = 0, pc = o->bb[b].pc; pc < o->bb[b].end && *n < 4000; pc += d.len) {
        pcs[(*n)++] = pc;
        opt_decode(o, pc, &d);
    }
}
static void opt_liveness(Opt *o)
{
    BOOL more = TRUE;
    uint32_t *pcs = o->pcs;
    uint64_t live[(OPT_SLOTS + 63) / 64];
    int b, n;
    OD d;
    while (more) {
        more = FALSE;
        for (b = o->nbb - 1; b >= 0; b--) {
            opt_live_out(o, b, live);
            opt_pcs(o, b, pcs, &n);
            while (n > 0)
                opt_live1(o, pcs[--n], live, &d);
            if (memcmp(live, &o->live[b * o->words], 8 * o->words)) {
                memcpy(&o->live[b * o->words], live, 8 * o->words);
                more = TRUE;
            }
        }
    }
}
/* the slots that are read from pc on */
static void opt_live_at(Opt *o, uint32_t pc, uint64_t *live)
{
    uint32_t *pcs = o->pcs;
    int b, n;
    OD d;
    for (b = 0; b < o->nbb - 1 && !(pc >= o->bb[b].pc && pc < o->bb[b].end); b++)
        ;
    opt_live_out(o, b, live);
    opt_pcs(o, b, pcs, &n);
    while (n > 0 && pcs[n - 1] >= pc)
        opt_live1(o, pcs[--n], live, &d);
}

static BOOL opt_reached(Opt *o, uint32_t pc)
{
    const OFrame *f = opt_fr(o, pc);
    uint32_t p = pc - f->pc;
    return !f->seen || f->seen[p] || f->f->made[p] || (f->made && f->made[p]) || (OFB(pc) & FB_REACH);
}

/* the loops from the start on, and which blocks are in the outermost one */
/* The blocks of the loop at h alone. A loop around it, which also leads to h, is compiled at its own head: as a part
   of this one it would be a second way around, and nothing could be said of the rounds. */
static void opt_region(Opt *o, int h, uint64_t *in)
{
    int w[OPT_BBS], m = 0, b, s;
    OB_SET(in, h);
    for (b = 0; b < o->nbb; b++) {
        uint32_t pc = o->bb[b].pc;
        OFrame *fr = opt_fr(o, pc);
        while (fr->up >= 0) {
            pc = fr->call;
            fr = &o->fr[fr->up];
        }
        for (s = 0; o->bb[b].seen && pc >= o->h && s < o->bb[b].ns; s++) {
            if (o->bb[b].s[s] == h && !opt_bit(in, b)) {
                OB_SET(in, b);
                w[m++] = b;
            }
        }
    }
    while (m) {
        int c = w[--m];
        for (b = 0; b < o->nbb; b++) {
            for (s = 0; o->bb[b].seen && !opt_bit(in, b) && s < o->bb[b].ns; s++) {
                if (o->bb[b].s[s] == c) {
                    OB_SET(in, b);
                    w[m++] = b;
                }
            }
        }
    }
}
static BOOL opt_loops(Opt *o)
{
    int i, k, n, b, h = opt_bb_at(o, o->h);
    uint64_t in[(OPT_BBS + 63) / 64] = { 0 };
    int stack[OPT_BBS * 2], at[OPT_BBS];
    uint8_t color[OPT_BBS] = { 0 };
    OD d;
    for (i = 0; i < o->nbb; i++)
        o->bb[i].seen = opt_reached(o, o->bb[i].pc);
    o->bb[h].seen = 1;
    opt_region(o, h, in);
    /* the back edges */
    n = 0;
    stack[n] = h;
    at[n++] = 0;
    color[h] = 1;
    while (n) {
        b = stack[n - 1];
        if (at[n - 1] == o->bb[b].ns) {
            color[b] = 2;
            n--;
            continue;
        }
        k = o->bb[b].s[at[n - 1]++];
        if (!o->bb[k].seen || !opt_bit(in, k))
            continue;
        if (!color[k]) {
            color[k] = 1;
            stack[n] = k;
            at[n++] = 0;
        } else if (color[k] == 1) {
            OLoopB *l;
            int w[OPT_BBS], m = 0, p;
            for (i = 0; i < o->nloop && o->loop[i].hbb != k; i++)
                ;
            if (i == OPT_LOOPS)
                return opt_refuse(o, "many loops"), FALSE;
            l = &o->loop[i];
            if (i == o->nloop) {
                o->nloop++;
                memset(l, 0, sizeof(*l));
                l->hbb = k;
                l->pc = o->bb[k].pc;
                OB_SET(l->body, k);
            }
            if (!opt_bit(l->body, b)) {
                OB_SET(l->body, b);
                w[m++] = b;
            }
            while (m) {
                int c = w[--m], s;
                for (p = 0; p < o->nbb; p++) {
                    if (!o->bb[p].seen || opt_bit(l->body, p))
                        continue;
                    for (s = 0; s < o->bb[p].ns; s++) {
                        if (o->bb[p].s[s] == c) {
                            OB_SET(l->body, p);
                            w[m++] = p;
                            break;
                        }
                    }
                }
            }
        }
    }
    /* the one at the start is the first */
    for (i = 0; i < o->nloop && o->loop[i].hbb != h; i++)
        ;
    if (i == o->nloop)
        return opt_refuse(o, "no loop"), FALSE;
    if (i) {
        OLoopB t = o->loop[0];
        o->loop[0] = o->loop[i];
        o->loop[i] = t;
    }
    for (i = 1; i < o->nloop; i++) {
        if (!opt_bit(o->loop[0].body, o->loop[i].hbb))
            o->loop[i--] = o->loop[--o->nloop];
    }
    for (i = 0; i < o->nloop; i++) {
        OLoopB *l = &o->loop[i];
        int best = -1, sz = 0;
        for (k = 0; k < o->nloop; k++) {
            int c = 0, w;
            if (k == i || !opt_bit(o->loop[k].body, l->hbb))
                continue;
            for (w = 0; w < (int)countof(l->body); w++)
                c += __builtin_popcountll(o->loop[k].body[w]);
            if (best < 0 || c < sz) {
                best = k;
                sz = c;
            }
        }
        l->parent = best;
    }
    for (i = 0; i < o->nloop; i++) {
        for (k = o->loop[i].parent, o->loop[i].depth = 1; k >= 0; k = o->loop[k].parent) {
            if (++o->loop[i].depth > OPT_LOOPS)
                return opt_refuse(o, "loops"), FALSE;
        }
    }
    for (b = 0; b < o->nbb; b++) {
        o->bb[b].in = opt_bit(o->loop[0].body, b);
        for (i = 0; i < o->nloop; i++) {
            if (opt_bit(o->loop[i].body, b) &&
                (o->bb[b].loop < 0 || o->loop[i].depth > o->loop[o->bb[b].loop].depth))
                o->bb[b].loop = i;
        }
    }
    /* each has one way in, and what is written in it */
    for (b = 0; b < o->nbb; b++) {
        uint32_t pc;
        if (!o->bb[b].seen)
            continue;
        for (k = 0; k < o->bb[b].ns; k++) {
            int s = o->bb[b].s[k];
            for (i = 0; o->bb[b].in && i < o->nloop; i++) {
                if (s != o->loop[i].hbb && opt_bit(o->loop[i].body, s) && !opt_bit(o->loop[i].body, b))
                    return opt_refuse(o, "two ways in"), FALSE;
            }
        }
        if (!o->bb[b].in)
            continue;
        for (pc = o->bb[b].pc; pc < o->bb[b].end; pc += d.len) {
            int op = o->ops[pc], m = 0;
            opt_decode(o, pc, &d);
            if (op == RV_PUTEL)
                m = 1 << OM_EL | 1 << OM_TA;
            if (op == RV_PUTF)
                m = 1 << OM_PROP;
            if (op == RV_PUTVR || op == RV_SETVR || op == RV_SETVRK || op == RV_PUTVAR || op == RV_PUTVRC ||
                op == RV_ADDVR || op == RV_ADDVRC)
                m = 1 << OM_VAR;
            for (i = o->bb[b].loop; i >= 0; i = o->loop[i].parent) {
                o->loop[i].kills |= m;
                for (k = 0; k < d.nd; k++)
                    OB_SET(o->loop[i].defs, d.d[k]);
                for (k = d.gone; k < d.gone_to; k++)
                    OB_SET(o->loop[i].defs, k);
            }
        }
    }
    /* reverse post order, with the ways out of a loop after it */
    memset(color, 0, sizeof(color));
    n = 0;
    o->nrpo = 0;
    stack[n] = h;
    at[n++] = 0;
    color[h] = 1;
    while (n) {
        int s[2], ns = o->bb[b = stack[n - 1]].ns;
        if (at[n - 1] == ns) {
            o->rpo[o->nrpo++] = b;
            n--;
            continue;
        }
        s[0] = o->bb[b].s[0];
        s[1] = ns > 1 ? o->bb[b].s[1] : -1;
        if (ns == 2 && o->bb[s[1]].in && !opt_bit(o->loop[o->bb[b].loop].body, s[1])) {
            k = s[0];
            s[0] = s[1];
            s[1] = k;
        }
        k = s[at[n - 1]++];
        if (!o->bb[k].in || color[k])
            continue;
        color[k] = 1;
        stack[n] = k;
        at[n++] = 0;
    }
    for (i = 0; i < o->nrpo / 2; i++) {
        k = o->rpo[i];
        o->rpo[i] = o->rpo[o->nrpo - 1 - i];
        o->rpo[o->nrpo - 1 - i] = k;
    }
    return TRUE;
}

/* ---- the SSA form ---- */

static BOOL opt_in_loop(Opt *o, int ib, int l)
{
    int k;
    for (k = o->ib[ib].loop; k >= 0; k = o->loop[k].parent) {
        if (k == l)
            return TRUE;
    }
    return FALSE;
}
static BOOL opt_dom(Opt *o, int a, int b)
{
    while (b > a)
        b = o->ib[b].idom;
    return a == b;
}

static void opt_append(Opt *o, int ib, int v)
{
    OIB *b = &o->ib[ib];
    o->i[v].next = -1;
    o->i[v].bb = ib;
    if (b->last >= 0)
        o->i[b->last].next = v;
    else
        b->first = v;
    b->last = v;
}
static int opt_new(Opt *o, int ib, int op, int t, int a, int b, int c, int64_t imm)
{
    OI *i;
    if (o->ni == OPT_INS) {
        opt_refuse(o, "many instructions");
        o->ni--;
        return o->ni;
    }
    i = &o->i[o->ni];
    memset(i, 0, sizeof(*i));
    i->op = op;
    i->t = t;
    i->a = a;
    i->b = b;
    i->c = c;
    i->imm = imm;
    i->snap = i->chain = -1;
    i->lo = INT32_MIN;
    i->hi = INT32_MAX;
    opt_append(o, ib, o->ni);
    return o->ni++;
}

/* the state of the slots at pc for a way out */
static int opt_snap(Opt *o, const int16_t *st, uint32_t pc)
{
    uint64_t live[(OPT_SLOTS + 63) / 64];
    OSnap *s;
    const OFrame *fr;
    int i, same;
    if (o->nsnap == OPT_SNAPS || o->nsnap_e + o->ns > OPT_SNAP_E) {
        opt_refuse(o, "many states");
        return 0;
    }
    opt_live_at(o, pc, live);
    s = &o->snap[o->nsnap];
    memset(s, 0, sizeof(*s));
    s->pc = pc;
    s->start = o->nsnap_e;
    for (fr = opt_fr(o, pc); fr->up > 0; fr = &o->fr[fr->up])
        ;
    same = fr->up < 0 ? o->ns : fr->win;
    fr = opt_fr(o, pc);
    for (i = 0; i < o->ns; i++) {
        BOOL old = o->fr[0].tmp[i] == 1 && opt_bit(o->old, i);
        int v = st[i], tmp = fr->tmp[i];
        if (i < same && v == o->orig[i])
            continue;
        if (tmp == 2 || (tmp ? v < 0 : !opt_bit(live, i))) {
            if (tmp == 1 && opt_bit(live, i))
                opt_refuse(o, "a temp that is gone");
            if (!old)
                continue;
            /* a temp from before the loop that is gone: the way out gives its reference back */
            v = -1;
        } else if (v < 0) {
            opt_refuse(o, "a slot of two kinds");
            continue;
        }
        o->se[o->nsnap_e].old = old;
        o->se[o->nsnap_e].slot = i;
        o->se[o->nsnap_e++].v = v;
        s->n++;
    }
    return o->nsnap++;
}
/* the one for the instruction now */
static int opt_here(Opt *o)
{
    if (o->cur_snap < 0)
        o->cur_snap = opt_snap(o, o->st, o->pc);
    return o->cur_snap;
}

/* An instruction whose result depends on a, b, c and imm only, and on memory of the class mem if that is not
   negative. A check when fb is not 0. */
static int opt_pure(Opt *o, int op, int t, int a, int b, int c, int64_t imm, int mem, int fb)
{
    int ib = o->cur, l = o->ib[ib].loop, ver = mem < 0 ? 0 : o->ver[mem], h, v, hoisted = -1, k;
    const int arg[3] = { a, b, c };
    for (; l >= 0; l = o->loop[l].parent) {
        for (k = 0; k < 3; k++) {
            if (arg[k] >= 0 && opt_in_loop(o, o->i[arg[k]].bb, l))
                break;
        }
        if (k < 3 || (mem >= 0 && (o->loop[l].kills >> mem & 1)) || (fb && (OFB(o->loop[l].pc) & FB_NOHOIST)))
            break;
        ib = o->loop[l].pib;
        hoisted = l;
    }
    h = (op * 31 + a * 7 + b * 131 + c * 17 + (int)imm * 5 + t) & 511;
    for (v = o->hash[h]; v >= 0; v = o->i[v].chain) {
        OI *i = &o->i[v];
        if (i->op == op && i->t == t && i->a == a && i->b == b && i->c == c && i->imm == imm && i->ver == ver &&
            opt_dom(o, i->bb, ib))
            return v;
    }
    v = opt_new(o, ib, op, t, a, b, c, imm);
    o->i[v].ver = ver;
    o->i[v].chain = o->hash[h];
    o->hash[h] = v;
    if (fb) {
        o->i[v].fb = hoisted >= 0 ? FB_NOHOIST : fb;
        o->i[v].fbpc = hoisted >= 0 ? o->loop[hoisted].pc : o->pc;
        o->i[v].snap = hoisted >= 0 ? o->loop[hoisted].psnap : opt_here(o);
    }
    return v;
}

static void opt_sample(Opt *o, int v, JSValue h)
{
    o->i[v].h = h;
    o->i[v].hk = 1;
}
static int opt_ki(Opt *o, int t, int32_t n)
{
    int cur = o->cur, v;
    o->cur = 0;
    v = opt_pure(o, O_KI, t, -1, -1, -1, n, -1, 0);
    o->cur = cur;
    o->i[v].lo = o->i[v].hi = n;
    opt_sample(o, v, t == T_BOOL ? JS_MKVAL(JS_TAG_BOOL, n) : JS_NewInt32(o->j->ctx, n));
    return v;
}
static int opt_kd(Opt *o, double d)
{
    int cur = o->cur, v;
    o->cur = 0;
    v = opt_pure(o, O_KD, T_F64, -1, -1, -1, (int64_t)float64_as_uint64(d), -1, 0);
    o->cur = cur;
    opt_sample(o, v, __JS_NewFloat64(o->j->ctx, d));
    return v;
}
static int opt_ku(Opt *o, int t)
{
    int cur = o->cur, v;
    o->cur = 0;
    v = opt_pure(o, O_KU, t, -1, -1, -1, 0, -1, 0);
    o->cur = cur;
    opt_sample(o, v, t == T_NULL ? JS_NULL : JS_UNDEFINED);
    return v;
}

/* an object that the code of the function keeps */
static int opt_ko(Opt *o, JSObject *p)
{
    int cur = o->cur, v;
    if (o->j->f->objects >= JIT_OBJECTS)
        return opt_refuse(o, "many objects");
    jit_known(o->j, p);
    o->cur = 0;
    v = opt_pure(o, O_KO, T_OBJ, -1, -1, -1, (intptr_t)p, -1, 0);
    o->cur = cur;
    opt_sample(o, v, JS_MKPTR(JS_TAG_OBJECT, p));
    return v;
}
/* memory of the class mem changes here */
static void opt_kill(Opt *o, int mem)
{
    int l;
    o->ver[mem] = ++o->nver;
    for (l = o->ib[o->cur].loop; l >= 0; l = o->loop[l].parent) {
        if (!(o->loop[l].kills >> mem & 1)) {
            o->loop[l].kills |= 1 << mem;
            o->again = TRUE;
        }
    }
}

static BOOL opt_num(Opt *o, int v, double *d)
{
    return o->i[v].hk && jnum(&o->i[v].h, d);
}
/* a number as a double */
static int opt_d(Opt *o, int v)
{
    double d;
    int r;
    if (o->i[v].t == T_F64)
        return v;
    if (o->i[v].op == O_KI)
        return opt_kd(o, o->i[v].imm);
    r = opt_pure(o, O_I2D, T_F64, v, -1, -1, 0, -1, 0);
    if (opt_num(o, v, &d))
        opt_sample(o, r, __JS_NewFloat64(o->j->ctx, d));
    return r;
}
static BOOL opt_is_num(Opt *o, int v) { return T_IS_NUM(o->i[v].t); }

/* The low 32 bits of the double v, when it is sure to be a whole number that is exact, -1 when it is not.
   lo and hi are its range. */
static int opt_low(Opt *o, int v, int depth, int64_t *lo, int64_t *hi)
{
    const int64_t top = 1ll << 53;
    int64_t la, ha, lb, hb, w, x, y, z;
    int op = o->i[v].op, a, b, r;
    if (op == O_KD) {
        double d = JS_VALUE_GET_FLOAT64(o->i[v].h);
        if (!(d >= -(double)top && d <= (double)top) || d != (double)(int64_t)d)
            return -1;
        *lo = *hi = (int64_t)d;
        return opt_ki(o, T_INT, (int32_t)(uint32_t)(uint64_t)*lo);
    }
    if (op == O_I2D || op == O_U2D) {
        *lo = op == O_U2D ? 0 : o->i[o->i[v].a].lo;
        *hi = op == O_U2D ? UINT32_MAX : o->i[o->i[v].a].hi;
        return o->i[v].a;
    }
    if ((op != O_FADD && op != O_FSUB && op != O_FMUL) || depth > 6)
        return -1;
    a = o->i[v].a;
    b = o->i[v].b;
    a = opt_low(o, a, depth + 1, &la, &ha);
    if (a < 0)
        return -1;
    b = opt_low(o, b, depth + 1, &lb, &hb);
    if (b < 0)
        return -1;
    if (op == O_FADD) {
        *lo = la + lb;
        *hi = ha + hb;
    } else if (op == O_FSUB) {
        *lo = la - hb;
        *hi = ha - lb;
    } else {
        if ((double)max_int64(-la, ha) * (double)max_int64(-lb, hb) > (double)top)
            return -1;
        w = la * lb;
        x = la * hb;
        y = ha * lb;
        z = ha * hb;
        *lo = min_int64(min_int64(w, x), min_int64(y, z));
        *hi = max_int64(max_int64(w, x), max_int64(y, z));
    }
    if (*lo < -top || *hi > top)
        return -1;
    if (o->i[a].op == O_KI && o->i[b].op == O_KI) {
        uint32_t p = (uint32_t)o->i[a].imm, q = (uint32_t)o->i[b].imm;
        return opt_ki(o, T_INT, (int32_t)(op == O_FADD ? p + q : op == O_FSUB ? p - q : p * q));
    }
    if (o->i[a].op == O_KI && op != O_FSUB) {
        r = a;
        a = b;
        b = r;
    }
    return opt_pure(o, op == O_FADD ? O_ADD : op == O_FSUB ? O_SUB : O_MUL, T_INT, a, b, -1, 1, -1, 0);
}

/* a value as an int32 as the operators for bits see it */
static int opt_bits(Opt *o, int v)
{
    int r;
    double d;
    int32_t n = 0;
    switch (o->i[v].t) {
    case T_INT: case T_BOOL: return v;
    case T_UNDEF: case T_NULL: return opt_ki(o, T_INT, 0);
    case T_F64: break;
    default: return opt_refuse(o, "bits");
    }
    if (o->i[v].op == O_I2D || o->i[v].op == O_U2D)
        return o->i[v].a;
    if (o->i[v].op == O_KD) {
        goasm_number_to_int32(o->i[v].h, &n);
        return opt_ki(o, T_INT, n);
    }
    {
        int64_t lo, hi;
        r = opt_low(o, v, 0, &lo, &hi);
        if (r >= 0) {
            if (!o->i[r].hk && opt_num(o, v, &d)) {
                goasm_number_to_int32(o->i[v].h, &n);
                opt_sample(o, r, JS_NewInt32(o->j->ctx, n));
            }
            return r;
        }
    }
    if (OFB(o->pc) & FB_BAD)
        return opt_refuse(o, "a large number as bits");
    r = opt_pure(o, O_TOI32, T_INT, v, -1, -1, 0, -1, FB_BAD);
    if (opt_num(o, v, &d)) {
        goasm_number_to_int32(o->i[v].h, &n);
        opt_sample(o, r, JS_NewInt32(o->j->ctx, n));
    }
    return r;
}
/* a number as an index */
static int opt_index(Opt *o, int v)
{
    int r;
    double d;
    if (o->i[v].t == T_INT)
        return v;
    if (o->i[v].t != T_F64)
        return opt_refuse(o, "index");
    if (o->i[v].op == O_I2D)
        return o->i[v].a;
    if (OFB(o->pc) & FB_BAD)
        return opt_refuse(o, "an index that is no int");
    r = opt_pure(o, O_D2I, T_INT, v, -1, -1, 0, -1, FB_BAD);
    if (opt_num(o, v, &d))
        opt_sample(o, r, JS_NewInt32(o->j->ctx, d == (int32_t)d ? (int32_t)d : 0));
    return r;
}

static int32_t opt_iop(int op, int32_t a, int32_t b)
{
    switch (op) {
    case O_AND: return a & b;
    case O_OR: return a | b;
    case O_XOR: return a ^ b;
    case O_SHL: return (int32_t)((uint32_t)a << (b & 31));
    case O_SAR: return a >> (b & 31);
    default: return (int32_t)((uint32_t)a >> (b & 31));
    }
}
/* an operator for bits */
static int opt_bitop(Opt *o, int op, int a, int b)
{
    int r;
    double x, y;
    a = opt_bits(o, a);
    b = opt_bits(o, b);
    if (o->bad)
        return 0;
    if (o->i[a].op == O_KI && o->i[b].op == O_KI && op != O_SHR)
        return opt_ki(o, T_INT, opt_iop(op, o->i[a].imm, o->i[b].imm));
    if (o->i[b].op == O_KI && o->i[a].t == T_INT &&
        (((op == O_OR || op == O_XOR) && !o->i[b].imm) || (op == O_AND && o->i[b].imm == -1) ||
         ((op == O_SHL || op == O_SAR) && !(o->i[b].imm & 31)))) {
        if (o->i[a].op != O_ADD && o->i[a].op != O_SUB && o->i[a].op != O_MUL)
            return a;
        /* a value of its own: a can be one whose low bits alone are kept (opt_loose) */
        op = O_OR;
        b = opt_ki(o, T_INT, 0);
    }
    if (o->i[a].op == O_KI && (op == O_AND || op == O_OR || op == O_XOR)) {
        r = a;
        a = b;
        b = r;
    }
    r = opt_pure(o, op, T_INT, a, b, -1, 0, -1, 0);
    if (opt_num(o, a, &x) && opt_num(o, b, &y))
        opt_sample(o, r, JS_NewInt32(o->j->ctx, opt_iop(op, (int32_t)x, (int32_t)y)));
    if (op == O_SHR && !(o->i[b].op == O_KI && (o->i[b].imm & 31))) {
        /* an uint32 */
        BOOL dbl = (OFB(o->pc) & FB_DBL) || (o->i[r].hk && JS_VALUE_GET_INT(o->i[r].h) < 0);
        int q = dbl ? opt_pure(o, O_U2D, T_F64, r, -1, -1, 0, -1, 0) :
            opt_pure(o, O_POS, T_INT, r, -1, -1, 0, -1, FB_DBL);
        if (o->i[r].hk) {
            if (dbl)
                opt_sample(o, q, __JS_NewFloat64(o->j->ctx, (uint32_t)JS_VALUE_GET_INT(o->i[r].h)));
            else
                opt_sample(o, q, o->i[r].h);
        }
        return q;
    }
    return r;
}

/* + - * on numbers */
static int opt_arith(Opt *o, int op, int a, int b)
{
    static const uint8_t fop[] = { O_FADD, O_FSUB, O_FMUL };
    double x, y, z = 0;
    BOOL known = opt_num(o, a, &x) && opt_num(o, b, &y);
    int r;
    if (!opt_is_num(o, a) || !opt_is_num(o, b))
        return opt_refuse(o, "no numbers");
    if (known)
        z = op == O_ADD ? x + y : op == O_SUB ? x - y : x * y;
    if (o->i[a].t == T_INT && o->i[b].t == T_INT && !(OFB(o->pc) & FB_DBL) &&
        (!known || (z >= INT32_MIN && z <= INT32_MAX && !(z == 0 && signbit(z))))) {
        if (o->i[a].op == O_KI && o->i[b].op == O_KI && known)
            return opt_ki(o, T_INT, (int32_t)z);
        if (o->i[a].op == O_KI && op != O_SUB) {
            r = a;
            a = b;
            b = r;
        }
        if (o->i[b].op == O_KI && o->i[b].imm == 0 && op != O_MUL)
            return a;
        r = opt_pure(o, op, T_INT, a, b, -1, 0, -1, FB_DBL);
        if (known)
            opt_sample(o, r, JS_NewInt32(o->j->ctx, (int32_t)z));
        return r;
    }
    a = opt_d(o, a);
    b = opt_d(o, b);
    r = opt_pure(o, fop[op - O_ADD], T_F64, a, b, -1, 0, -1, 0);
    if (known)
        opt_sample(o, r, __JS_NewFloat64(o->j->ctx, z));
    return r;
}

/* fn(a, b) for doubles, or fn(a) when b is -1 */
static int opt_call(Opt *o, const void *fn, int a, int b)
{
    return opt_pure(o, O_CALL, T_F64, a, b, -1, (intptr_t)fn, -1, 0);
}

/* A double that is a whole number, as an int when it is one. */
static int opt_whole(Opt *o, int v, BOOL known, double z)
{
    int r;
    if ((OFB(o->pc) & FB_DBL) || (known && !(z == (int32_t)z && !(z == 0 && signbit(z)))))
        return v;
    r = opt_pure(o, O_D2I, T_INT, v, -1, -1, 1, -1, FB_DBL);
    if (known)
        opt_sample(o, r, JS_NewInt32(o->j->ctx, (int32_t)z));
    return r;
}

static int opt_bin(Opt *o, int op, int a, int b)
{
    double x, y;
    BOOL known = opt_num(o, a, &x) && opt_num(o, b, &y);
    int r;
    if (o->bad)
        return 0;
    switch (op) {
    case OP_add: return opt_arith(o, O_ADD, a, b);
    case OP_sub: return opt_arith(o, O_SUB, a, b);
    case OP_mul: return opt_arith(o, O_MUL, a, b);
    case OP_and: return opt_bitop(o, O_AND, a, b);
    case OP_or: return opt_bitop(o, O_OR, a, b);
    case OP_xor: return opt_bitop(o, O_XOR, a, b);
    case OP_shl: return opt_bitop(o, O_SHL, a, b);
    case OP_sar: return opt_bitop(o, O_SAR, a, b);
    case OP_shr: return opt_bitop(o, O_SHR, a, b);
    }
    if (!opt_is_num(o, a) || !opt_is_num(o, b))
        return opt_refuse(o, "no numbers");
    if (op == OP_mod && o->i[a].t == T_INT && o->i[b].t == T_INT && !(OFB(o->pc) & FB_DBL) &&
        (!known || (x >= 0 && y > 0))) {
        r = opt_pure(o, O_IMOD, T_INT, a, b, -1, 0, -1, FB_DBL);
        if (known)
            opt_sample(o, r, JS_NewInt32(o->j->ctx, (int32_t)x % (int32_t)y));
        return r;
    }
    a = opt_d(o, a);
    b = opt_d(o, b);
    if (op == OP_div) {
        r = opt_pure(o, O_FDIV, T_F64, a, b, -1, 0, -1, 0);
        if (known)
            opt_sample(o, r, __JS_NewFloat64(o->j->ctx, x / y));
        return r;
    }
    r = opt_call(o, op == OP_mod ? (const void *)jl_mod : (const void *)jl_pow, a, b);
    if (known)
        opt_sample(o, r, __JS_NewFloat64(o->j->ctx, op == OP_mod ? fmod(x, y) : js_pow(x, y)));
    return r;
}

/* a compare of the kind rel (REL_*), as a bool */
enum { OC_LT, OC_LE, OC_GT, OC_GE, OC_EQ, OC_NE };
static int opt_on(Opt *o, int v);
static int opt_compare(Opt *o, int rel, int a, int b)
{
    int ta = o->i[a].t, tb = o->i[b].t;
    if (o->bad)
        return 0;
    if (rel >= OC_EQ && (ta == tb || (T_IS_NUM(ta) && T_IS_NUM(tb))) &&
        (ta == T_BOOL || ta == T_OBJ))
        return opt_pure(o, O_ICMP, T_BOOL, a, b, -1, rel | (ta == T_OBJ) << 4, -1, 0);
    if (rel >= OC_EQ && ta != tb && T_IS_ON(ta) && T_IS_ON(tb) && (ta == T_ON || tb == T_ON)) {
        a = opt_on(o, a);
        b = opt_on(o, b);
        ta = tb = T_ON;
    }
    if (rel >= OC_EQ && ta == T_ON && tb == T_ON)
        return opt_pure(o, O_ICMP, T_BOOL, a, b, -1, rel | 16, -1, 0);
    if (rel >= OC_EQ && ((ta == T_UNDEF || ta == T_NULL) || (tb == T_UNDEF || tb == T_NULL))) {
        /* == has undefined and null as the same, and for === only the same one comes here with the same type */
        if (ta == tb)
            return opt_ki(o, T_BOOL, rel == OC_EQ);
        if ((ta == T_UNDEF || ta == T_NULL) && (tb == T_UNDEF || tb == T_NULL))
            return opt_refuse(o, "undefined and null");
        if (ta == T_ON || tb == T_ON)
            return opt_refuse(o, "an object or null and undefined");
        return opt_ki(o, T_BOOL, rel == OC_NE);
    }
    if (!T_IS_NUM(ta) || !T_IS_NUM(tb))
        return opt_refuse(o, "compare");
    if (ta == T_INT && tb == T_INT) {
        if (o->i[a].op == O_KI && o->i[b].op == O_KI) {
            int64_t x = o->i[a].imm, y = o->i[b].imm;
            return opt_ki(o, T_BOOL, rel == OC_LT ? x < y : rel == OC_LE ? x <= y : rel == OC_GT ? x > y :
                          rel == OC_GE ? x >= y : rel == OC_EQ ? x == y : x != y);
        }
        if (o->i[a].op == O_KI) {
            static const uint8_t swap[] = { OC_GT, OC_GE, OC_LT, OC_LE, OC_EQ, OC_NE };
            int t = a;
            a = b;
            b = t;
            rel = swap[rel];
        }
        return opt_pure(o, O_ICMP, T_BOOL, a, b, -1, rel, -1, 0);
    }
    return opt_pure(o, O_FCMP, T_BOOL, opt_d(o, a), opt_d(o, b), -1, rel, -1, 0);
}
/* the truth of a value, as a bool */
static int opt_truth(Opt *o, int v)
{
    if (o->bad)
        return 0;
    switch (o->i[v].t) {
    case T_BOOL: return v;
    case T_UNDEF: case T_NULL: return opt_ki(o, T_BOOL, 0);
    case T_OBJ: return opt_ki(o, T_BOOL, 1);
    case T_ON: return opt_pure(o, O_ICMP, T_BOOL, v, opt_pure(o, O_KO, T_ON, -1, -1, -1, 0, -1, 0), -1, OC_NE | 16, -1, 0);
    case T_INT:
        if (o->i[v].op == O_KI)
            return opt_ki(o, T_BOOL, o->i[v].imm != 0);
        return opt_pure(o, O_ICMP, T_BOOL, v, opt_ki(o, T_INT, 0), -1, OC_NE, -1, 0);
    case T_F64: return opt_pure(o, O_TRUTH, T_BOOL, v, -1, -1, 0, -1, 0);
    default: return opt_refuse(o, "truth");
    }
}
static int opt_bnot(Opt *o, int v)
{
    OI *i = &o->i[v];
    static const uint8_t not[] = { OC_GE, OC_GT, OC_LE, OC_LT, OC_NE, OC_EQ };
    if (i->op == O_KI)
        return opt_ki(o, T_BOOL, !i->imm);
    if (i->op == O_BNOT)
        return i->a;
    if (i->op == O_ICMP)
        return opt_pure(o, O_ICMP, T_BOOL, i->a, i->b, -1, not[i->imm & 15] | (i->imm & 16), -1, 0);
    return opt_pure(o, O_BNOT, T_BOOL, v, -1, -1, 0, -1, 0);
}

/* The value at ptr + index * 16 + disp, which is as q now. dep: the check that it is there. */
/* v as an object or null */
static int opt_on(Opt *o, int v)
{
    return o->i[v].t == T_NULL ? opt_pure(o, O_KO, T_ON, -1, -1, -1, 0, -1, 0) : v;
}
/* v, which is an object from here on when it can be null too */
static int opt_some(Opt *o, int v)
{
    int n, i;
    if (o->bad || o->i[v].t != T_ON)
        return v;
    n = opt_pure(o, O_NN, T_OBJ, v, -1, -1, 0, -1, FB_REACH);
    if (o->i[v].hk && JS_VALUE_GET_TAG(o->i[v].h) == JS_TAG_OBJECT)
        opt_sample(o, n, o->i[v].h);
    for (i = 0; i < o->ns; i++) {
        if (o->st[i] == v)
            o->st[i] = n;
    }
    return n;
}
static int opt_ldv(Opt *o, int ptr, int index, int64_t disp, int dep, int mem, const JSValue *q)
{
    int t = jt_of(*q), v, fb = OFB(o->pc);
    double d;
    if (fb & FB_BAD) {
        if ((t != T_OBJ && t != T_NULL) || (fb & FB_MANY))
            return opt_refuse(o, "a value of many kinds");
        v = opt_pure(o, O_LDV, T_ON, ptr, index, dep, disp, OM_REF, FB_MANY);
        opt_sample(o, v, *q);
        return v;
    }
    if (t == T_UNK)
        return opt_refuse(o, "a value that this does not have");
    if (t == T_INT && (fb & FB_DBL))
        t = T_F64;
    v = opt_pure(o, O_LDV, t, ptr, index, dep, disp, t >= T_OBJ ? OM_REF : mem, t == T_INT ? FB_DBL : FB_BAD);
    if (t == T_F64 && jnum(q, &d))
        opt_sample(o, v, __JS_NewFloat64(o->j->ctx, d));
    else
        opt_sample(o, v, *q);
    if (t == T_UNDEF || t == T_NULL)
        return opt_ku(o, t);
    return v;
}

static JSObject *opt_obj(Opt *o, int v)
{
    if (o->bad)
        return NULL;
    if (o->i[v].t != T_OBJ) {
        opt_refuse(o, "no object");
        return NULL;
    }
    if (!o->i[v].hk) {
        opt_refuse(o, "no sample of an object");
        return NULL;
    }
    return JS_VALUE_GET_OBJ(o->i[v].h);
}

/* the length and the elements of an array, with checks of its class and of the key */
static BOOL opt_element(Opt *o, int a, int *key, JSObject *p, int *ptr, int *dep, uint32_t *at)
{
    int g, len;
    double k;
    if (OFB(o->pc) & (FB_OOB | FB_BAD))
        return opt_refuse(o, OFB(o->pc) & FB_OOB ? "an index that is not inside" : "arrays of many kinds"), FALSE;
    if (!p->u.array.count)
        return opt_refuse(o, "an empty array"), FALSE;
    *key = opt_index(o, *key);
    if (o->bad)
        return FALSE;
    g = opt_pure(o, O_GCLASS, 0, a, -1, -1, p->class_id, -1, FB_BAD);
    len = opt_pure(o, O_LDLEN, T_INT, a, g, -1, 0, OM_ARR, 0);
    o->i[len].lo = 0;
    if (p->class_id == JS_CLASS_ARRAY)
        o->i[len].hi = 1 << 30; /* values of 16 bytes */
    *dep = opt_pure(o, O_GBOUND, 0, *key, len, -1, 0, -1, FB_OOB);
    *ptr = opt_pure(o, O_LDPTR, T_PTR, a, g, -1, 0, OM_ARR, 0);
    *at = p->u.array.count - 1;
    if (opt_num(o, *key, &k) && k >= 0 && k < p->u.array.count)
        *at = (uint32_t)k;
    return TRUE;
}

/* the unit at key of the string s */
static int opt_unit(Opt *o, int s, int key)
{
    const JSString *p;
    int g, len, v;
    double k;
    if (o->bad)
        return 0;
    if (!o->i[s].hk)
        return opt_refuse(o, "no sample of a string");
    p = JS_VALUE_GET_STRING(o->i[s].h);
    if (OFB(o->pc) & (FB_OOB | FB_BAD))
        return opt_refuse(o, "a unit that is not inside");
    key = opt_index(o, key);
    if (o->bad)
        return 0;
    v = opt_pure(o, O_STRH, T_INT, s, -1, -1, 0, -1, 0);
    g = opt_pure(o, O_GWIDE, 0, v, -1, -1, p->is_wide_char, -1, FB_BAD);
    len = opt_pure(o, O_STRL, T_INT, v, -1, -1, 0, -1, 0);
    o->i[len].lo = 0;
    len = opt_pure(o, O_GBOUND, 0, key, len, -1, 0, -1, FB_OOB);
    v = opt_pure(o, O_LDCH, T_INT, s, key, opt_pure(o, O_NOP, 0, len, g, -1, 0, -1, 0), p->is_wide_char, -1, 0);
    o->i[v].lo = 0;
    o->i[v].hi = p->is_wide_char ? 65535 : 255;
    if (p->len)
        opt_sample(o, v, JS_NewInt32(o->j->ctx, string_get(p, opt_num(o, key, &k) && k >= 0 && k < p->len ? (int)k : 0)));
    return v;
}

static int opt_getel(Opt *o, int a, int key)
{
    JSObject *p;
    const JTyped *t;
    int ptr, dep, v;
    uint32_t at;
    if (o->bad)
        return 0;
    if (o->i[a].t == T_STR)
        return opt_refuse(o, "a unit of a string");
    a = opt_some(o, a);
    p = opt_obj(o, a);
    if (!p)
        return 0;
    if (p->class_id == JS_CLASS_ARRAY) {
        if (!opt_element(o, a, &key, p, &ptr, &dep, &at))
            return 0;
        return opt_ldv(o, ptr, key, 0, dep, OM_EL, &p->u.array.u.values[at]);
    }
    t = jit_typed_of(p);
    if (!t)
        return opt_refuse(o, "an object with an index");
    if (!opt_element(o, a, &key, p, &ptr, &dep, &at))
        return 0;
    v = opt_pure(o, O_LDN, t->x ? T_F64 : T_INT, ptr, key, dep, t - jit_typed_tab, OM_TA, 0);
    switch (t->kind) {
    case E_U8: o->i[v].lo = 0; o->i[v].hi = 255; break;
    case E_S8: o->i[v].lo = -128; o->i[v].hi = 127; break;
    case E_U16: o->i[v].lo = 0; o->i[v].hi = 65535; break;
    case E_S16: o->i[v].lo = -32768; o->i[v].hi = 32767; break;
    }
    if (t->x) {
        opt_sample(o, v, __JS_NewFloat64(o->j->ctx, t->kind == E_F64 ? p->u.array.u.double_ptr[at] :
                                         p->u.array.u.float_ptr[at]));
    } else {
        int32_t n = t->kind == E_U8 ? p->u.array.u.uint8_ptr[at] : t->kind == E_S8 ? p->u.array.u.int8_ptr[at] :
            t->kind == E_U16 ? p->u.array.u.uint16_ptr[at] : t->kind == E_S16 ? p->u.array.u.int16_ptr[at] :
            p->u.array.u.int32_ptr[at];
        opt_sample(o, v, JS_NewInt32(o->j->ctx, n));
        if (t->c == JS_CLASS_UINT32_ARRAY) {
            BOOL dbl = (OFB(o->pc) & FB_DBL) || n < 0;
            int r = dbl ? opt_pure(o, O_U2D, T_F64, v, -1, -1, 0, -1, 0) :
                opt_pure(o, O_POS, T_INT, v, -1, -1, 0, -1, FB_DBL);
            opt_sample(o, r, dbl ? __JS_NewFloat64(o->j->ctx, (uint32_t)n) : JS_NewInt32(o->j->ctx, n));
            return r;
        }
    }
    return v;
}

static int opt_store(Opt *o, int op, int ptr, int index, int v, int64_t imm, int mem, int fb)
{
    int s = opt_new(o, o->cur, op, 0, ptr, index, v, imm);
    o->i[s].snap = opt_here(o);
    o->i[s].fb = fb;
    o->i[s].fbpc = o->pc;
    opt_kill(o, mem);
    return s;
}
/* any value at ptr + index * 16 + disp */
static void opt_stv(Opt *o, int ptr, int index, int v, int64_t disp, int mem)
{
    int t = o->i[v].t;
    if ((T_IS_NUM(t) || t == T_BOOL) && !(OFB(o->pc) & FB_REF)) {
        opt_store(o, O_STV, ptr, index, v, disp, mem, FB_REF);
        return;
    }
    opt_store(o, O_STR, ptr, index, v, disp, mem, FB_BAD);
    opt_kill(o, OM_REF);
}
/* v is a new element of the array p, which is the value a, at its end. key: the index, or -1. */
static int opt_push(Opt *o, int a, int key, int v, JSObject *p)
{
    JSObject *proto = p->shape->proto;
    int g, r;
    if (OFB(o->pc) & FB_BAD)
        return opt_refuse(o, "a store behind the end");
    if (!p->fast_array || !p->extensible || p->shape != o->j->ctx->array_shape ||
        !(get_shape_prop(p->shape)->flags & JS_PROP_WRITABLE) || !proto || !proto->is_std_array_prototype ||
        JS_VALUE_GET_TAG(p->prop[0].u.value) != JS_TAG_INT || JS_VALUE_GET_INT(p->prop[0].u.value) != p->u.array.count)
        return opt_refuse(o, "an array with something else");
    if (key >= 0)
        key = opt_index(o, key);
    if (o->bad)
        return 0;
    g = opt_pure(o, O_GSHAPE, 0, a, -1, -1, jit_shape_id(o->j, p->shape), -1, FB_BAD);
    opt_pure(o, O_GCLASS, 0, a, g, -1, JS_CLASS_ARRAY, -1, FB_BAD);
    r = opt_store(o, O_PUSH, a, key, v, (intptr_t)proto, OM_ARR, FB_BAD);
    opt_kill(o, OM_PROP);
    if (key >= 0) {
        opt_kill(o, OM_EL);
        opt_kill(o, OM_REF);
    }
    return r;
}
static void opt_putel(Opt *o, int a, int key, int v)
{
    JSObject *p;
    const JTyped *t;
    int ptr, dep;
    uint32_t at;
    a = o->bad ? a : opt_some(o, a);
    if (o->bad || !(p = opt_obj(o, a)))
        return;
    if (OFB(o->pc) & FB_BAD) {
        opt_refuse(o, "a store over a value");
        return;
    }
    if (p->class_id == JS_CLASS_ARRAY) {
        double k;
        if ((OFB(o->pc) & FB_OOB) || !p->u.array.count ||
            (opt_num(o, key, &k) && k == p->u.array.count && p->shape == o->j->ctx->array_shape)) {
            opt_push(o, a, key, v, p);
            return;
        }
        if (opt_element(o, a, &key, p, &ptr, &dep, &at))
            opt_stv(o, ptr, key, v, 0, OM_EL);
        return;
    }
    t = jit_typed_of(p);
    if (!t) {
        opt_refuse(o, "a store to an object");
        return;
    }
    if (!opt_is_num(o, v)) {
        opt_refuse(o, "a store of no number");
        return;
    }
    if (t->x) {
        v = opt_d(o, v);
    } else if (t->c == JS_CLASS_UINT8C_ARRAY) {
        if (o->i[v].t != T_INT) {
            opt_refuse(o, "a clamped double");
            return;
        }
        v = opt_pure(o, O_MAX, T_INT, v, opt_ki(o, T_INT, 0), -1, 0, -1, 0);
        v = opt_pure(o, O_MIN, T_INT, v, opt_ki(o, T_INT, 255), -1, 0, -1, 0);
    } else {
        v = opt_bits(o, v);
    }
    if (!o->bad && opt_element(o, a, &key, p, &ptr, &dep, &at))
        opt_store(o, O_STN, ptr, key, v, t - jit_typed_tab, OM_TA, FB_BAD);
}

static BOOL opt_shape_ok(Opt *o, JSObject *p)
{
    if (!p->shape->is_hashed)
        return opt_refuse(o, "a shape of its own"), FALSE;
    if (!p->shape->jit_pinned && ++o->nshape > 60)
        return opt_refuse(o, "many shapes"), FALSE;
    return TRUE;
}
static int opt_getf(Opt *o, int a, JSAtom atom)
{
    JSObject *p, *q;
    JSProperty *pr = NULL;
    JSShapeProperty *prs = NULL;
    int g, v;
    uint32_t id;
    if (o->bad)
        return 0;
    if (o->i[a].t == T_STR && atom == JS_ATOM_length) {
        v = opt_pure(o, O_STRH, T_INT, a, -1, -1, 0, -1, 0);
        v = opt_pure(o, O_STRL, T_INT, v, -1, -1, 0, -1, 0);
        o->i[v].lo = 0;
        if (o->i[a].hk)
            opt_sample(o, v, JS_NewInt32(o->j->ctx, JS_VALUE_GET_STRING(o->i[a].h)->len));
        return v;
    }
    if (o->i[a].t == T_STR) {
        /* a method of strings */
        p = goasm_field_proto(o->j->ctx, JS_MKVAL(JS_TAG_STRING, 0), atom);
        if (!p)
            return opt_refuse(o, "a property of a string");
        jit_rely(p);
        g = -1;
    } else {
        a = opt_some(o, a);
        if (!(p = opt_obj(o, a)))
            return 0;
        g = -2;
    }
    if (OFB(o->pc) & FB_BAD)
        return opt_refuse(o, "an object of many kinds");
    for (q = p; q; q = jit_up(q->shape)) {
        prs = find_own_property(&pr, q, atom);
        if (prs)
            break;
        if (q->is_exotic && !goasm_field_goes_on(q, atom))
            return opt_refuse(o, "exotic");
        if (q == p && g == -2 && q->is_exotic && q->class_id != JS_CLASS_ARRAY && !jit_typed_of(q))
            return opt_refuse(o, "exotic");
    }
    if (!q)
        return opt_refuse(o, "no property");
    if ((prs->flags & JS_PROP_TMASK) == JS_PROP_GETSET && atom == JS_ATOM_length && jit_typed_of(p) && g == -2 &&
        pr->u.getset.getter && pr->u.getset.getter->class_id == JS_CLASS_C_FUNCTION &&
        (void *)pr->u.getset.getter->u.cfunc.c_function.generic == (void *)js_typed_array_get_length) {
        /* the length of a typed array: its own property can only come with another shape */
        if (!opt_shape_ok(o, p))
            return 0;
        id = jit_shape_id(o->j, p->shape);
        g = opt_pure(o, O_GSHAPE, 0, a, -1, -1, id, -1, FB_BAD);
        g = opt_pure(o, O_GCLASS, 0, a, g, -1, p->class_id, -1, FB_BAD);
        opt_pure(o, O_GEPOCH, 0, -1, -1, -1, o->j->rt->jit_proto_epoch, -1, FB_BAD);
        v = opt_pure(o, O_LDLEN, T_INT, a, g, -1, 0, -1, 0);
        o->i[v].lo = 0;
        opt_sample(o, v, JS_NewInt32(o->j->ctx, p->u.array.count));
        return v;
    }
    if (prs->flags & JS_PROP_TMASK)
        return opt_refuse(o, "accessor");
    if (g == -2 && !p->shape->is_hashed) {
        /* a shape of its own, which can change: this very object, and the epoch */
        if (p->is_exotic || o->j->f->objects >= JIT_OBJECTS)
            return opt_refuse(o, "a shape of its own");
        jit_rely(p);
        jit_known(o->j, p);
        g = opt_pure(o, O_GID, 0, a, -1, -1, jit_low(p), -1, FB_BAD);
    } else if (g == -2 && q != p) {
        if (!opt_shape_ok(o, p))
            return 0;
        g = opt_pure(o, O_GSHAPE, 0, a, -1, -1, jit_shape_id(o->j, p->shape), -1, FB_BAD);
        if (p->is_exotic)
            g = opt_pure(o, O_GCLASS, 0, a, g, -1, p->class_id, -1, FB_BAD);
        else if (p->shape->exotic)
            return opt_refuse(o, "exotic");
        else
            p->shape->jit_no_exotic = TRUE;
    }
    if (g == -2 && q == p) {
        if (!opt_shape_ok(o, p))
            return 0;
        id = jit_shape_id(o->j, p->shape);
        g = opt_pure(o, O_GSHAPE, 0, a, -1, -1, id, -1, FB_BAD);
        v = opt_pure(o, O_LDPROPS, T_PTR, a, g, -1, 0, -1, 0);
        return opt_ldv(o, v, -1, (pr - p->prop) * 16, g, OM_PROP, &pr->u.value);
    }
    /* of a prototype, or of this one object */
    opt_pure(o, O_GEPOCH, 0, -1, -1, -1, o->j->rt->jit_proto_epoch, -1, FB_BAD);
    if (q->shape->is_hashed || __JS_AtomIsTaggedInt(atom))
        return opt_refuse(o, "of a prototype");
    if (JS_VALUE_GET_TAG(pr->u.value) == JS_TAG_OBJECT &&
        (JS_VALUE_GET_OBJ(pr->u.value)->class_id == JS_CLASS_BYTECODE_FUNCTION ||
         JS_VALUE_GET_OBJ(pr->u.value)->class_id == JS_CLASS_C_FUNCTION) && js_const_func(q, pr)) {
        /* a function as a constant: a write of another one changes the epoch (js_const_value) */
        return opt_ko(o, JS_VALUE_GET_OBJ(pr->u.value));
    }
    if (q != p)
        return opt_refuse(o, "a value of a prototype");
    v = opt_pure(o, O_KP, T_PTR, -1, -1, -1, (intptr_t)&pr->u.value, -1, 0);
    return opt_ldv(o, v, -1, 0, g, OM_PROP, &pr->u.value);
}

/* ---- calls ---- */

/* a place in the loop for the code of p, which is called now */
static void opt_frame(Opt *o, int fi, int argc, BOOL this, int d, JSObject *p)
{
    Jit *j = o->j;
    OFrame *up = opt_fr(o, o->pc), *f = &o->fr[o->nfr];
    RVFunc *rf = jit_rf(j, p);
    JFunc *g, *root;
    int i, lo = o->f->lo;
    OD c;
    if (!rf || rf->realm != j->ctx || rf->var_ref_count || jit_shift(rf, argc) || opt_catches(rf) || o->nfr == OPT_FRAMES ||
        fi + rf->fofs + rf->fsize > OPT_SLOTS || o->len + rf->code_len > o->f->rf->code_len + OPT_INLINED) {
        opt_refuse(o, "a call that is too much");
        return;
    }
    opt_decode(o, o->pc, &c);
    jit_func(j, up->f);
    g = jit_inlined(j, o->pc + c.len - up->pc, lo + fi, rf, d < 0 ? -1 : lo + d, argc, FALSE);
    jit_func(j, o->f);
    if (!g) {
        opt_refuse(o, "a call");
        return;
    }
    if (jit_inline_room(j, g) && o->room <= fi)
        o->room = fi + 1;
    jit_known(j, p);
    memset(f, 0, sizeof(*f));
    f->f = g;
    root = rf->jit;
    if (root && (root->made[0] || (root->seen && root->seen[0]))) {
        f->made = root->made;
        f->seen = root->seen ? root->seen : root->made;
    }
    f->func = p;
    f->up = up - o->fr;
    f->pc = o->len;
    f->len = rf->code_len;
    f->call = o->pc;
    f->win = fi - this;
    f->argc = argc;
    f->res = d;
    f->this = this;
    f->lo = fi;
    f->base = fi + rf->fofs;
    f->top = f->base + rf->fsize;
    memcpy(f->tmp, up->tmp, sizeof(f->tmp));
    for (i = f->win; i < OPT_SLOTS; i++)
        f->tmp[i] = i < f->lo || i == f->lo || i >= f->top || (i >= f->base && i < f->base + rf->temp0) ? 2 : i >= f->base;
    memcpy(o->ops + o->len, g->ops, rf->code_len);
    o->len += rf->code_len;
    o->nfr++;
    o->replan = TRUE;
}
/* the same for a function with register code: its slots as they are at its start */
static void opt_enter(Opt *o, int f, int fi, int argc, BOOL this, int d, JSObject *p)
{
    OFrame *fr = opt_callee(o, o->pc);
    int i, n, t;
    if (OFB(o->pc) & FB_BAD) {
        opt_refuse(o, "a call of many functions");
        return;
    }
    if (!fr) {
        opt_frame(o, fi, argc, this, d, p);
        return;
    }
    if (fr->func != p) {
        opt_refuse(o, "a call of another function");
        return;
    }
    if (o->i[f].op != O_KO)
        opt_pure(o, O_GID, 0, f, -1, -1, jit_low(p), -1, FB_BAD);
    n = fr->f->rf->arg_count;
    t = this ? o->st[fi - 1] : opt_ku(o, T_UNDEF);
    for (i = fi; i < fr->top; i++) {
        if (i > fi && i <= fi + argc && i <= fi + n && o->st[i] < 0)
            opt_refuse(o, "an argument of an unknown kind");
        if (i == fi || i >= fr->base)
            o->st[i] = -2;
        else if (i > fi + argc || i > fi + n)
            o->st[i] = opt_ku(o, T_UNDEF);
    }
    o->st[fi + 1 + n] = t;
    if (this)
        o->st[fi - 1] = -2;
}
/* the return with the value v */
static void opt_ret(Opt *o, int v)
{
    const OFrame *fr = opt_fr(o, o->pc);
    int i;
    if (o->bad)
        return;
    for (i = fr->win; i < fr->top; i++)
        o->st[i] = -2;
    if (fr->res >= 0)
        o->st[fr->res] = v;
}

/* The call of the function in slot fi with argc arguments after it, and this before it. The result goes to
   slot d. */
static void opt_callf(Opt *o, int fi, int argc, BOOL this, int d)
{
    int f = o->st[fi], a[3], i, v = -1, g;
    JSObject *p;
    const void *fn;
    double x = 0, y = 0;
    BOOL known;
    if (o->bad || !(p = opt_obj(o, f)))
        return;
    if (p->class_id == JS_CLASS_BYTECODE_FUNCTION) {
        opt_enter(o, f, fi, argc, this, d, p);
        return;
    }
    if (p->class_id != JS_CLASS_C_FUNCTION) {
        opt_refuse(o, "a call of something else");
        return;
    }
    if (p->u.cfunc.realm != o->j->ctx || o->j->f->objects >= JIT_OBJECTS || argc > 3 || (OFB(o->pc) & FB_BAD)) {
        opt_refuse(o, "a built-in");
        return;
    }
    for (i = 0; i < argc; i++) {
        a[i] = o->st[fi + 1 + i];
        if (a[i] < 0) {
            opt_refuse(o, "an argument of an unknown kind");
            return;
        }
    }
    if (o->i[f].op != O_KO) {
        jit_known(o->j, p);
        opt_pure(o, O_GID, 0, f, -1, -1, jit_low(p), -1, FB_BAD);
    }
    fn = (const void *)p->u.cfunc.c_function.generic;
    if (this && fn == js_array_push && p->u.cfunc.magic == 0 && argc == 1) {
        JSObject *q = opt_obj(o, o->st[fi - 1]);
        if (q && q->class_id == JS_CLASS_ARRAY) {
            v = opt_push(o, o->st[fi - 1], -1, a[0], q);
            if (!o->bad && d >= 0) {
                v = opt_pure(o, O_LDLEN, T_INT, o->st[fi - 1], v, -1, 0, OM_ARR, 0);
                o->i[v].lo = 0;
                opt_sample(o, v, JS_NewInt32(o->j->ctx, q->u.array.count + 1));
            }
        } else {
            opt_refuse(o, "a push");
        }
        goto done;
    }
    if (this && fn == js_string_charCodeAt && argc == 1 && o->st[fi - 1] >= 0 && o->i[o->st[fi - 1]].t == T_STR) {
        v = opt_unit(o, o->st[fi - 1], a[0]);
        goto done;
    }
    /* functions of numbers */
    for (i = 0; i < argc; i++) {
        if (!opt_is_num(o, a[i])) {
            opt_refuse(o, "a built-in with no number");
            return;
        }
    }
    known = argc > 0 && opt_num(o, a[0], &x) && (argc < 2 || opt_num(o, a[1], &y));
    if (fn == (void *)js_math_imul && argc == 2) {
        a[0] = opt_bits(o, a[0]);
        a[1] = opt_bits(o, a[1]);
        if (o->bad)
            return;
        v = opt_pure(o, O_MUL, T_INT, a[0], a[1], -1, 1, -1, 0);
        if (opt_num(o, a[0], &x) && opt_num(o, a[1], &y))
            opt_sample(o, v, JS_NewInt32(o->j->ctx, (int32_t)((uint32_t)(int32_t)x * (uint32_t)(int32_t)y)));
    } else if (fn == (void *)sqrt && argc == 1) {
        v = opt_pure(o, O_FSQRT, T_F64, opt_d(o, a[0]), -1, -1, 0, -1, 0);
        x = sqrt(x);
    } else if ((fn == (void *)floor || fn == (void *)ceil) && argc == 1) {
        if (o->i[a[0]].t == T_INT) {
            v = a[0];
        } else {
            v = opt_pure(o, O_FRND, T_F64, a[0], -1, -1, fn == (void *)ceil, -1, 0);
            x = fn == (void *)ceil ? ceil(x) : floor(x);
            if (known)
                opt_sample(o, v, __JS_NewFloat64(o->j->ctx, x));
            v = opt_whole(o, v, known, x);
        }
    } else if (fn == (void *)fabs && argc == 1) {
        if (o->i[a[0]].t == T_INT && !(OFB(o->pc) & FB_DBL)) {
            v = opt_pure(o, O_ABS, T_INT, a[0], -1, -1, 0, -1, FB_DBL);
            o->i[v].lo = 0;
            if (known)
                opt_sample(o, v, JS_NewInt32(o->j->ctx, (int32_t)fabs(x)));
        } else {
            v = opt_pure(o, O_FABS, T_F64, opt_d(o, a[0]), -1, -1, 0, -1, 0);
            x = fabs(x);
        }
    } else if (fn == (void *)js_math_min_max && argc == 2) {
        BOOL max = p->u.cfunc.magic != 0;
        if (o->i[a[0]].t == T_INT && o->i[a[1]].t == T_INT) {
            v = opt_pure(o, max ? O_MAX : O_MIN, T_INT, a[0], a[1], -1, 0, -1, 0);
            if (known)
                opt_sample(o, v, JS_NewInt32(o->j->ctx, (int32_t)(max ? max_int64(x, y) : min_int64(x, y))));
        } else {
            v = opt_call(o, max ? (const void *)jl_max : (const void *)jl_min, opt_d(o, a[0]), opt_d(o, a[1]));
            known = known && !isnan(x) && !isnan(y);
            x = max ? js_fmax(x, y) : js_fmin(x, y);
        }
    } else if (p->u.cfunc.cproto == JS_CFUNC_f_f && argc == 1) {
        v = opt_call(o, fn, opt_d(o, a[0]), -1);
        known = known && !isnan(x);
        if (known)
            x = ((double (*)(double))fn)(x);
    } else if ((fn == (void *)js_pow || fn == (void *)atan2) && argc == 2) {
        v = opt_call(o, fn == (void *)atan2 ? (const void *)jl_atan2 : (const void *)jl_pow, opt_d(o, a[0]), opt_d(o, a[1]));
        x = fn == (void *)atan2 ? atan2(x, y) : js_pow(x, y);
    } else {
        opt_refuse(o, "a built-in");
        return;
    }
    if (known && !o->i[v].hk)
        opt_sample(o, v, __JS_NewFloat64(o->j->ctx, x));
 done:
    if (o->bad)
        return;
    for (g = fi - this; g <= fi + argc; g++)
        o->st[g] = -2;
    if (d >= 0)
        o->st[d] = v;
}

static void opt_putf(Opt *o, int a, JSAtom atom, int v)
{
    JSObject *p;
    JSProperty *pr;
    JSShapeProperty *prs;
    int g;
    a = o->bad ? a : opt_some(o, a);
    if (o->bad || !(p = opt_obj(o, a)))
        return;
    if (OFB(o->pc) & FB_BAD) {
        opt_refuse(o, "an object of many kinds");
        return;
    }
    if (!opt_shape_ok(o, p))
        return;
    prs = find_own_property(&pr, p, atom);
    if (!prs || (prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE | JS_PROP_LENGTH)) != JS_PROP_WRITABLE) {
        opt_refuse(o, "a new property");
        return;
    }
    g = opt_pure(o, O_GSHAPE, 0, a, -1, -1, jit_shape_id(o->j, p->shape), -1, FB_BAD);
    g = opt_pure(o, O_LDPROPS, T_PTR, a, g, -1, 0, -1, 0);
    opt_stv(o, g, -1, v, (pr - p->prop) * 16, OM_PROP);
}

/* closure variables */
static JSVarRef *opt_vr(Opt *o, int idx)
{
    const OFrame *fr = opt_fr(o, o->pc);
    if (fr->up >= 0 && o->f->rf->var_ref_count)
        opt_refuse(o, "a variable of a caller");
    return (fr->up < 0 ? o->j->func : fr->func)->u.func.var_refs[idx];
}
static int opt_var(Opt *o, int idx)
{
    return opt_pure(o, O_VARP, T_PTR, -1, -1, -1, (intptr_t)opt_vr(o, idx), -1, 0);
}

static int opt_const(Opt *o, const JSValue *k)
{
    switch (jt_of(*k)) {
    case T_INT: return opt_ki(o, T_INT, JS_VALUE_GET_INT(*k));
    case T_BOOL: return opt_ki(o, T_BOOL, JS_VALUE_GET_BOOL(*k));
    case T_F64: return opt_kd(o, JS_VALUE_GET_FLOAT64(*k));
    case T_UNDEF: return opt_ku(o, T_UNDEF);
    case T_NULL: return opt_ku(o, T_NULL);
    default: return opt_refuse(o, "a constant");
    }
}

static int opt_get(Opt *o, int slot)
{
    if (o->st[slot] < 0)
        return opt_refuse(o, o->st[slot] == -1 ? "a slot of an unknown kind" : "a slot that is gone");
    return o->st[slot];
}
static void opt_set(Opt *o, int slot, int v)
{
    o->st[slot] = v;
}

/* one instruction. cond gets the value of a branch. */
static void opt_op(Opt *o, uint32_t pc, int *cond)
{
    const uint8_t *ip = o->ops + pc + 1;
    const OFrame *fr = opt_fr(o, pc);
    const JSValue *K = fr->f->rf->k;
    int op = ip[-1], v, n, neg, base = fr->base;
    double d;
    o->pc = pc;
    o->cur_snap = -1;
#define G(n) opt_get(o, SL(n))
#define CK(n) opt_const(o, &K[ip[n]])
    switch (op) {
    case RV_MOV: case RV_MOVL: case RV_SETL: case RV_MOVT: case RV_TMOV:
        opt_set(o, SL(0), G(1)); break;
    case RV_MOVW: case RV_SETLW: opt_set(o, SW(0), opt_get(o, SW(2))); break;
    case RV_LOADK: case RV_LOADKL: opt_set(o, SL(0), CK(1)); break;
    case RV_LOADKW: opt_set(o, SW(0), opt_const(o, &K[get_u32(ip + 2)])); break;
    case RV_GETLC: opt_set(o, SL(0), G(1)); break;
    case RV_PUTLC: (void)G(0); opt_set(o, SL(0), G(1)); break;
    case RV_CHKLW:
        (void)opt_get(o, SW(0));
        if (ip[2])
            opt_refuse(o, "this again");
        break;
    case RV_SETUNI: o->st[SL(0)] = -2; break;
    case RV_ADD: case RV_ADDL: opt_set(o, SL(0), opt_bin(o, OP_add, G(1), G(2))); break;
    case RV_ADDK: case RV_ADDKL: opt_set(o, SL(0), opt_bin(o, OP_add, G(1), CK(2))); break;
    case RV_SUB: case RV_SUBL: opt_set(o, SL(0), opt_bin(o, OP_sub, G(1), G(2))); break;
    case RV_SUBK: case RV_SUBKL: opt_set(o, SL(0), opt_bin(o, OP_sub, G(1), CK(2))); break;
    case RV_KADD: opt_set(o, SL(0), opt_bin(o, OP_add, CK(1), G(2))); break;
    case RV_KSUB: opt_set(o, SL(0), opt_bin(o, OP_sub, CK(1), G(2))); break;
    case RV_MUL ... RV_POWK:
        n = op - RV_MUL;
        opt_set(o, SL(0), opt_bin(o, rv_bin_ops[n >> 1], G(1), n & 1 ? CK(2) : G(2)));
        break;
    case RV_KSHL: opt_set(o, SL(0), opt_bin(o, OP_shl, CK(1), G(2))); break;
    case RV_ADDLOC: opt_set(o, SL(0), opt_bin(o, OP_add, G(0), G(1))); break;
    case RV_ADDLOCK: opt_set(o, SL(0), opt_bin(o, OP_add, G(0), CK(1))); break;
    case RV_NOT:
        v = opt_bits(o, G(1));
        if (!o->bad) {
            n = opt_pure(o, O_NOT, T_INT, v, -1, -1, 0, -1, 0);
            if (opt_num(o, v, &d))
                opt_sample(o, n, JS_NewInt32(o->j->ctx, ~(int32_t)d));
            opt_set(o, SL(0), n);
        }
        break;
    case RV_NEG:
        v = G(1);
        if (o->bad)
            break;
        if (!opt_is_num(o, v)) {
            opt_refuse(o, "no number");
        } else if (o->i[v].t == T_INT && !(OFB(pc) & FB_DBL) && !(opt_num(o, v, &d) && d == 0)) {
            n = opt_pure(o, O_NEG, T_INT, v, -1, -1, 0, -1, FB_DBL);
            if (opt_num(o, v, &d))
                opt_sample(o, n, JS_NewInt32(o->j->ctx, -(int32_t)d));
            opt_set(o, SL(0), n);
        } else {
            n = opt_pure(o, O_FNEG, T_F64, opt_d(o, v), -1, -1, 0, -1, 0);
            if (opt_num(o, v, &d))
                opt_sample(o, n, __JS_NewFloat64(o->j->ctx, -d));
            opt_set(o, SL(0), n);
        }
        break;
    case RV_PLUS:
        v = G(1);
        if (!o->bad && !opt_is_num(o, v))
            opt_refuse(o, "no number");
        opt_set(o, SL(0), v);
        break;
    case RV_INC: case RV_DEC:
        opt_set(o, SL(0), opt_bin(o, op == RV_INC ? OP_add : OP_sub, G(1), opt_ki(o, T_INT, 1)));
        break;
    case RV_POSTINC: case RV_POSTDEC:
        v = G(1);
        n = opt_bin(o, op == RV_POSTINC ? OP_add : OP_sub, v, opt_ki(o, T_INT, 1));
        opt_set(o, SL(0), v);
        opt_set(o, SL(0) + 1, n);
        break;
    case RV_GETF: case RV_GETFL: case RV_GETFT:
        opt_set(o, SL(0), opt_getf(o, G(1), get_u32(ip + 2)));
        break;
    case RV_PUTF:
        opt_putf(o, G(0), get_u32(ip + 3), ip[2] & RV_PUT_VAL_K ? CK(1) : G(1));
        break;
    case RV_GETVR: case RV_GETVRL: case RV_GETVAR: case RV_GETVARU: case RV_GETVRC: {
        JSVarRef *vr = opt_vr(o, get_u16(ip + 1));
        v = opt_var(o, get_u16(ip + 1));
        opt_set(o, SL(0), opt_ldv(o, v, -1, 0, -1, OM_VAR, vr->pvalue));
        break;
    }
    case RV_PUTVR: case RV_SETVR: case RV_SETVRK: case RV_PUTVAR: case RV_PUTVRC: {
        JSVarRef *vr = opt_vr(o, get_u16(ip + 1));
        v = op == RV_SETVRK ? CK(0) : G(0);
        if (o->bad)
            break;
        if (o->f->up) {
            opt_refuse(o, "a variable of a caller");
            break;
        }
        if ((OFB(pc) & FB_BAD) || jt_of(*vr->pvalue) == T_UNK || vr->is_const) {
            opt_refuse(o, "a store to a variable");
            break;
        }
        jit_var_written(o->j, vr);
        /* it can become read-only */
        if (op == RV_PUTVAR)
            opt_pure(o, O_GEPOCH, 0, -1, -1, -1, o->j->rt->jit_proto_epoch, -1, FB_BAD);
        opt_stv(o, opt_var(o, get_u16(ip + 1)), -1, v, 0, OM_VAR);
        break;
    }
    case RV_GETEL: case RV_GETELT: opt_set(o, SL(0), opt_getel(o, G(1), G(2))); break;
    case RV_GETELK: case RV_GETELKT: opt_set(o, SL(0), opt_getel(o, G(1), CK(2))); break;
    case RV_CALL: case RV_CALLD:
        opt_callf(o, SL(0), ip[1], FALSE, op == RV_CALL ? SL(0) : -1);
        break;
    case RV_CALLM: case RV_CALLMD:
        opt_callf(o, SL(0), ip[1], TRUE, op == RV_CALLM ? SL(0) - 1 : -1);
        break;
    case RV_CALLML: case RV_CALLMLD:
        opt_here(o);
        opt_set(o, SL(1) - 1, G(0));
        opt_callf(o, SL(1), ip[2], TRUE, op == RV_CALLML ? SL(1) - 1 : -1);
        break;
    case RV_CALLS: case RV_CALLSD:
        opt_here(o);
        for (n = 0; n < ip[2]; n++)
            opt_set(o, SL(0) + ip[1] - n, G(3 + n));
        opt_callf(o, SL(0), ip[1], FALSE, op == RV_CALLS ? SL(0) : -1);
        break;
    case RV_GETEL3:
        v = G(2);
        n = opt_getel(o, G(1), v);
        opt_set(o, SL(0), n);
        break;
    case RV_PUTEL: opt_putel(o, G(0), G(1), G(2)); break;
    case RV_JF: case RV_JT: case RV_JFN: case RV_JTN: case RV_JFND: case RV_JTND:
        v = opt_truth(o, G(0));
        *cond = op == RV_JT || op == RV_JTN || op == RV_JTND || o->bad ? v : opt_bnot(o, v);
        break;
    case RV_LNOT:
        v = opt_truth(o, G(1));
        if (!o->bad)
            opt_set(o, SL(0), opt_bnot(o, v));
        break;
    case RV_GOTO: case RV_JMPW: case RV_POLL: case RV_FREE: break;
    case RV_LT ... RV_SNEK:
        n = op - RV_LT;
        neg = n >> 1;
        v = opt_compare(o, neg < 4 ? neg : neg & 1 ? OC_NE : OC_EQ, G(1), n & 1 ? CK(2) : G(2));
        opt_set(o, SL(0), v);
        break;
    case RV_JISF: case RV_JIST: case RV_ISX:
        v = op == RV_ISX ? G(1) : G(0);
        n = op == RV_ISX ? ip[2] : ip[1];
        if (o->bad)
            break;
        if (o->i[v].t == T_ON && n != 1)
            v = opt_bnot(o, opt_truth(o, v));
        else
            v = opt_ki(o, T_BOOL, (o->i[v].t == T_NULL && n != 1) || (o->i[v].t == T_UNDEF && n != 0));
        if (op == RV_ISX)
            opt_set(o, SL(0), v);
        else
            *cond = op == RV_JIST ? v : opt_bnot(o, v);
        break;
    case RV_JLTF ... RV_JSEQKT:
        n = op - RV_JLTF;
        v = opt_compare(o, n >> 2 < 4 ? n >> 2 : OC_EQ, G(0), n & 2 ? CK(1) : G(1));
        *cond = n & 1 || o->bad ? v : opt_bnot(o, v);
        break;
    case RV_THISC:
        v = opt_get(o, base - fr->f->rf->var_count - 1);
        if (!o->bad && o->i[v].t != T_OBJ)
            opt_refuse(o, "this is no object");
        opt_set(o, SL(0), v);
        break;
    case RV_RET: case RV_RETL: case RV_RETK: case RV_RETU: case RV_RETN ... RV_OP_COUNT - 1:
        n = op <= RV_RETU ? op - RV_RET : (op - RV_RETN) / (RV_RETN_MAX + 1);
        if (fr->up < 0)
            opt_refuse(o, "a return");
        else
            opt_ret(o, fr->res < 0 || n == 3 ? opt_ku(o, T_UNDEF) : n == 2 ? CK(0) : G(0));
        break;
    default:
        opt_refuse(o, "an instruction");
    }
    if (!o->bad && !o->replan) {
        /* the temps that it has taken */
        OD t;
        opt_decode(o, pc, &t);
        for (n = 0; n < t.nu; n++) {
            for (v = 0; v < t.nd && t.d[v] != t.u[n]; v++)
                ;
            if (fr->tmp[t.u[n]] == 1 && !(t.keep >> n & 1) && v == t.nd)
                o->st[t.u[n]] = -2;
        }
    }
#undef G
#undef CK
}

/* the slots at the start of the block ib, from the ends of those before it */
static void opt_merge(Opt *o, int ib, const uint64_t *live)
{
    int e, s, k, n = 0, from[64], idom;
    const OFrame *fr = opt_fr(o, o->pc);
    for (e = 0; e < o->nedge; e++) {
        if (o->edge[e].to == ib) {
            if (n == countof(from)) {
                opt_refuse(o, "many ways");
                return;
            }
            from[n++] = o->edge[e].from;
        }
    }
    idom = from[0];
    for (k = 1; k < n; k++) {
        int b = from[k];
        while (b != idom) {
            while (b > idom)
                b = o->ib[b].idom;
            while (idom > b)
                idom = o->ib[idom].idom;
        }
    }
    o->ib[ib].idom = idom;
    for (k = 0; k < OM_N; k++) {
        o->ver[k] = o->ib[from[0]].ver[k];
        for (e = 1; e < n; e++) {
            if (o->ib[from[e]].ver[k] != o->ver[k]) {
                o->ver[k] = ++o->nver;
                break;
            }
        }
    }
    for (s = 0; s < o->ns; s++) {
        int v = o->est[from[0] * o->ns + s], t, same = 1, dbl = 0, on = 0, bad = v < 0;
        t = v >= 0 ? o->i[v].t : 0;
        for (k = 1; k < n; k++) {
            int w = o->est[from[k] * o->ns + s];
            same &= w == v;
            bad |= w < 0;
            if (w >= 0 && v >= 0 && o->i[w].t != t) {
                if (T_IS_NUM(t) && T_IS_NUM(o->i[w].t))
                    dbl = 1;
                else if (T_IS_ON(t) && T_IS_ON(o->i[w].t))
                    on = 1;
                else
                    bad = 1;
            }
        }
        if (same) {
            o->st[s] = v;
            continue;
        }
        if (bad || (!fr->tmp[s] && !opt_bit(live, s))) {
            o->st[s] = -2;
            continue;
        }
        if (!on && (t == T_UNDEF || t == T_NULL)) {
            o->st[s] = v;
            continue;
        }
        if (o->npin + n > OPT_PINS) {
            opt_refuse(o, "many phis");
            return;
        }
        {
            int phi = opt_new(o, ib, O_PHI, dbl ? T_F64 : on ? T_ON : t, o->npin, n, -1, s), at = o->npin;
            int cur = o->cur;
            o->npin += n;
            for (k = 0; k < n; k++) {
                int w = o->est[from[k] * o->ns + s];
                o->cur = from[k];
                if (dbl)
                    w = opt_d(o, w);
                if (on)
                    w = opt_on(o, w);
                o->pin[at + k] = w;
                if (o->i[w].hk && (!o->i[phi].hk || (on && o->i[w].t == T_OBJ)))
                    opt_sample(o, phi, o->i[w].h);
            }
            o->cur = cur;
            o->st[s] = phi;
        }
    }
}

static void opt_end(Opt *o, int ib)
{
    memcpy(&o->est[ib * o->ns], o->st, o->ns * sizeof(o->st[0]));
    memcpy(o->ib[ib].ver, o->ver, sizeof(o->ver));
    o->ib[ib].made = 1;
}

/* the temp that is gone when the jump at the end of the block b is not taken, or -1 */
static int opt_drops(Opt *o, int b)
{
    const uint8_t *ip = o->ops + o->bb[b].last + 1;
    const OFrame *fr = opt_fr(o, o->bb[b].last);
    int base = fr->base;
    return (ip[-1] == RV_JFND || ip[-1] == RV_JTND) && fr->tmp[SL(0)] == 1 ? SL(0) : -1;
}

/* where the way from the block b to the code at the block s goes */
static int opt_edge(Opt *o, int ib, int b, int s)
{
    OBB *t = &o->bb[s];
    int to, l, n;
    if (!t->in) {
        int q = o->bb[b].ns == 2 && s == o->bb[b].s[0] ? opt_drops(o, b) : -1, was = q < 0 ? 0 : o->st[q];
        if (q >= 0)
            o->st[q] = -2;
        n = opt_snap(o, o->st, t->pc);
        if (q >= 0)
            o->st[q] = was;
        if (!t->seen) {
            o->snap[n].inside = 2;
        }
        return ~n;
    }
    to = t->ib;
    l = t->loop;
    if (o->loop[l].hbb == s && !opt_bit(o->loop[l].body, b))
        to = o->loop[l].pib;
    if (o->nedge == OPT_EDGES) {
        opt_refuse(o, "many ways");
        return 0;
    }
    o->edge[o->nedge].from = ib;
    o->edge[o->nedge++].to = to;
    return to;
}

static OIB *opt_ib(Opt *o, int loop, int bb)
{
    OIB *b = &o->ib[o->nib];
    memset(b, 0, sizeof(*b));
    b->first = b->last = b->cond = b->site = -1;
    b->loop = loop;
    b->bb = bb;
    b->t = b->f = 0;
    return b;
}

/* One pass. FALSE: refused, or again is set for another one, with what is a double now. */
static BOOL opt_build(Opt *o)
{
    int i, k, s, e, l;
    uint32_t pc;
    OD d;
    o->ni = o->nsnap = o->nsnap_e = o->nedge = o->npin = o->nib = 0;
    o->again = FALSE;
    memset(o->hash, -1, sizeof(o->hash));
    memset(o->ver, 0, sizeof(o->ver));
    o->nver = 0;
    for (i = 0; i < o->nrpo; i++) {
        OBB *b = &o->bb[o->rpo[i]];
        if (o->loop[b->loop].hbb == o->rpo[i]) {
            o->loop[b->loop].pib = o->nib;
            opt_ib(o, o->loop[b->loop].parent, -1);
            o->nib++;
            o->loop[b->loop].hib = o->nib;
            opt_ib(o, b->loop, o->rpo[i])->head = 1;
        } else {
            opt_ib(o, b->loop, o->rpo[i]);
        }
        b->ib = o->nib++;
        if (o->nib > OPT_IBS - 2)
            return opt_refuse(o, "many blocks"), FALSE;
    }
    for (i = 0; i < o->nrpo; i++) {
        int b = o->rpo[i], ib = o->bb[b].ib, cond = -1, n;
        const uint64_t *live = &o->live[b * o->words];
        OIB *B = &o->ib[ib];
        l = o->bb[b].loop;
        o->pc = o->bb[b].pc;
        if (B->head) {
            int pib = ib - 1;
            o->cur = pib;
            if (i == 0) {
                for (s = 0; s < o->ns; s++) {
                    int t = o->etype[s], v = -1;
                    if (!o->need[s]) {
                        o->st[s] = o->orig[s] = -1;
                        continue;
                    }
                    if (t == T_UNDEF || t == T_NULL) {
                        v = opt_ku(o, t);
                    } else {
                        if (t == T_INT && o->wide[0][s])
                            t = T_F64;
                        v = opt_new(o, 0, O_SLOT, t, -1, -1, -1, s);
                        if (o->j->hinted[o->j->lo + s]) {
                            JSValue h = o->j->hint[o->j->lo + s];
                            double x;
                            if (t == T_F64 && jnum(&h, &x))
                                h = __JS_NewFloat64(o->j->ctx, x);
                            if (jt_of(h) == t)
                                opt_sample(o, v, h);
                        }
                    }
                    o->st[s] = o->orig[s] = v;
                }
            } else {
                for (e = 0; e < o->nedge && o->edge[e].to != pib; e++)
                    ;
                if (e == o->nedge)
                    continue;
                opt_merge(o, pib, live);
                /* ints that are doubles in the loop */
                for (s = 0; s < o->ns; s++) {
                    if (o->st[s] >= 0 && o->wide[l][s] && o->i[o->st[s]].t == T_INT)
                        o->st[s] = opt_d(o, o->st[s]);
                }
            }
            if (o->bad)
                return FALSE;
            o->loop[l].psnap = opt_snap(o, o->st, o->loop[l].pc);
            o->snap[o->loop[l].psnap].inside = i == 0;
            o->ib[pib].cond = -1;
            o->ib[pib].t = ib;
            opt_end(o, pib);
            o->edge[o->nedge].from = pib;
            o->edge[o->nedge++].to = ib;
            B->idom = pib;
            for (k = 0; k < OM_N; k++) {
                if (o->loop[l].kills >> k & 1)
                    o->ver[k] = ++o->nver;
            }
            for (s = 0; s < o->ns; s++) {
                int v = o->st[s], phi, on;
                if (!opt_bit(o->loop[l].defs, s))
                    continue;
                if (!opt_bit(live, s) || opt_fr(o, o->pc)->tmp[s] == 2) {
                    o->st[s] = -2;
                    continue;
                }
                if (v < 0)
                    return opt_refuse(o, "a slot of an unknown kind that changes"), FALSE;
                on = o->wide[l][s] && T_IS_ON(o->i[v].t);
                if (!on && (o->i[v].t == T_UNDEF || o->i[v].t == T_NULL))
                    continue; /* checked at the end */
                phi = opt_new(o, ib, O_PHI, on ? T_ON : o->i[v].t, -1, 0, -1, s);
                if (o->i[v].hk)
                    opt_sample(o, phi, o->i[v].h);
                o->st[s] = phi;
            }
            o->loop[l].hsnap = opt_snap(o, o->st, o->loop[l].pc);
            o->snap[o->loop[l].hsnap].poll = 1;
        } else {
            for (e = 0; e < o->nedge && o->edge[e].to != ib; e++)
                ;
            if (e == o->nedge)
                continue; /* never reached */
            opt_merge(o, ib, live);
            for (e = 0; e < o->nedge && !o->bad; e++) {
                int q = o->edge[e].to == ib ? o->ib[o->edge[e].from].bb : -1;
                if (q >= 0 && o->bb[q].s[0] == b && (s = opt_drops(o, q)) >= 0)
                    o->st[s] = -2;
            }
        }
        if (o->bad)
            return FALSE;
        o->cur = ib;
        for (pc = o->bb[b].pc; pc < o->bb[b].end; pc += d.len) {
            opt_decode(o, pc, &d);
            cond = -1;
            opt_op(o, pc, &cond);
            if (o->bad || o->replan)
                return FALSE;
        }
        n = o->bb[b].ns;
        opt_decode(o, o->bb[b].last, &d);
        opt_end(o, ib);
        B->cond = -1;
        if (n == 0)
            return opt_refuse(o, "an end"), FALSE;
        if (n == 1) {
            B->t = opt_edge(o, ib, b, o->bb[b].s[0]);
        } else if (o->i[cond].op == O_KI) {
            /* s[0] is the next instruction, s[1] the jump */
            B->t = opt_edge(o, ib, b, o->bb[b].s[o->i[cond].imm != 0]);
        } else {
            B->cond = cond;
            B->f = opt_edge(o, ib, b, o->bb[b].s[0]);
            B->t = opt_edge(o, ib, b, o->bb[b].s[1]);
        }
        if (o->bad)
            return FALSE;
    }
    /* the phis of the loops */
    for (l = 0; l < o->nloop; l++) {
        int h = o->loop[l].hib, v, from[64], n = 0;
        if (!o->ib[h].made)
            continue;
        for (e = 0; e < o->nedge; e++) {
            if (o->edge[e].to != h)
                continue;
            if (n == countof(from))
                return opt_refuse(o, "many ways"), FALSE;
            from[n++] = o->edge[e].from;
        }
        /* a slot that is undefined or null at the start stays so */
        for (s = 0; s < o->ns; s++) {
            v = o->est[o->loop[l].pib * o->ns + s];
            if (v < 0 || (o->i[v].t != T_UNDEF && (o->i[v].t != T_NULL || o->wide[l][s])) || !opt_bit(o->loop[l].defs, s) ||
                !opt_bit(&o->live[o->loop[l].hbb * o->words], s))
                continue;
            for (k = 1; k < n; k++) {
                int w = o->est[from[k] * o->ns + s];
                if (w >= 0 && o->i[v].t == T_NULL && T_IS_ON(o->i[w].t))
                    o->again |= o->wide[l][s] = o->i[w].t != T_NULL;
                else if (w < 0 || o->i[w].t != o->i[v].t)
                    return opt_refuse(o, "undefined at first"), FALSE;
                if (o->wide[l][s])
                    break;
            }
        }
        for (v = o->ib[h].first; v >= 0 && o->i[v].op == O_PHI; v = o->i[v].next) {
            s = o->i[v].imm;
            if (o->npin + n > OPT_PINS)
                return opt_refuse(o, "many phis"), FALSE;
            o->i[v].a = o->npin;
            o->i[v].b = n;
            o->npin += n;
            for (k = 0; k < n; k++) {
                int w = o->est[from[k] * o->ns + s];
                if (w < 0)
                    return opt_refuse(o, "a slot of two kinds in a loop"), FALSE;
                if (o->i[w].t != o->i[v].t) {
                    if (o->i[v].t == T_F64 && o->i[w].t == T_INT) {
                        o->cur = from[k];
                        memcpy(o->ver, o->ib[from[k]].ver, sizeof(o->ver));
                        w = opt_d(o, w);
                    } else if (o->i[v].t == T_ON && T_IS_ON(o->i[w].t)) {
                        o->cur = from[k];
                        memcpy(o->ver, o->ib[from[k]].ver, sizeof(o->ver));
                        w = opt_on(o, w);
                    } else if ((o->i[v].t == T_INT && o->i[w].t == T_F64) ||
                               (o->i[v].t == T_OBJ && T_IS_ON(o->i[w].t))) {
                        o->wide[l][s] = 1;
                        o->again = TRUE;
                    } else {
                        return opt_refuse(o, "a slot of two kinds in a loop"), FALSE;
                    }
                }
                o->pin[o->i[v].a + k] = w;
            }
        }
    }
    return !o->bad && !o->again;
}

/* ---- better code ---- */

static int opt_rep(Opt *o, int v)
{
    while (v >= 0 && o->rep[v] != v)
        v = o->rep[v];
    return v;
}
static BOOL opt_is_guard(int op) { return op >= O_GSHAPE && op <= O_GWIDE; }

/* phi + off: which phi of the block ib v is */
static int opt_iv(Opt *o, int v, int ib, int *off)
{
    const OI *p = &o->i[v];
    *off = 0;
    if ((p->op == O_ADD || p->op == O_SUB) && o->i[p->b].op == O_KI && o->i[p->b].imm >= -64 && o->i[p->b].imm <= 64) {
        *off = p->op == O_ADD ? o->i[p->b].imm : -o->i[p->b].imm;
        p = &o->i[v = p->a];
    }
    return p->op == O_PHI && p->bb == ib && p->t == T_INT ? v : -1;
}
/* Loops whose head compares an int that changes by a constant with one that stays. Such a loop needs no count of
   polls in each round: it compares with a limit that is moved on every OPT_STRIDE rounds. */
static BOOL opt_counts(Opt *o, int l, int cb)
{
    static const uint8_t not[] = { OC_GE, OC_GT, OC_LE, OC_LT, OC_NE, OC_EQ };
    static const uint8_t swap[] = { OC_GT, OC_GE, OC_LT, OC_LE, OC_EQ, OC_NE };
    OLoopB *L = &o->loop[l];
    const OIB *B = &o->ib[cb];
    const OI *c;
    BOOL in;
    int k;
    if (B->cond < 0 || B->loop != l)
        return FALSE;
    c = &o->i[B->cond];
    if (c->op != O_ICMP || (c->imm & 16) || c->bb != cb)
        return FALSE;
    in = B->t >= 0 && opt_in_loop(o, B->t, l);
    if (in == (B->f >= 0 && opt_in_loop(o, B->f, l)))
        return FALSE;
    if (cb == L->hib && (in ? B->t : B->f) != cb) {
        /* the way out for a poll does the head again */
        for (k = B->first; k >= 0; k = o->i[k].next) {
            if (o->i[k].op >= O_STV)
                return FALSE;
        }
    }
    L->cb = cb;
    L->rel = in ? c->imm & 15 : not[c->imm & 15];
    L->x = c->a;
    L->n = c->b;
    if (o->i[L->x].op != O_KI && !opt_in_loop(o, o->i[L->x].bb, l)) {
        L->x = c->b;
        L->n = c->a;
        L->rel = swap[L->rel];
    }
    if (o->i[L->x].t != T_INT || o->i[L->n].t != T_INT || o->i[L->x].op == O_KI ||
        (o->i[L->n].op != O_KI && opt_in_loop(o, o->i[L->n].bb, l)) ||
        (L->iv = opt_iv(o, L->x, L->hib, &L->off)) < 0)
        return FALSE;
    c = &o->i[L->iv];
    L->step = 0;
    for (k = 1; k < c->b; k++) {
        int st;
        if (opt_iv(o, o->pin[c->a + k], L->hib, &st) != L->iv || !st || (L->step && L->step != st))
            return FALSE;
        L->step = st;
    }
    return L->step > 0 ? L->rel == OC_LT || L->rel == OC_LE || (L->rel == OC_NE && L->step == 1) :
        L->step < 0 && (L->rel == OC_GT || L->rel == OC_GE || (L->rel == OC_NE && L->step == -1));
}
static void opt_counted(Opt *o)
{
    int l, e, n, from;
    for (l = 0; l < o->nloop; l++) {
        OLoopB *L = &o->loop[l];
        L->counted = 0;
        if (!o->ib[L->hib].made)
            continue;
        from = n = 0;
        for (e = 0; e < o->nedge; e++) {
            if (o->edge[e].to == L->hib && o->edge[e].from != L->pib) {
                from = o->edge[e].from;
                n++;
            }
        }
        if (n == 1 && opt_counts(o, l, from))
            L->counted = 1;
        else if (opt_counts(o, l, L->hib))
            L->counted = 2;
    }
}
/* how much the phi v of the head of the loop l changes in each round, 0 when that is not known */
static int opt_step(Opt *o, int l, int v)
{
    const OI *c = &o->i[v];
    int k, st, step = 0;
    for (k = 1; k < c->b; k++) {
        if (opt_iv(o, o->pin[c->a + k], o->loop[l].hib, &st) != v || !st || (step && step != st))
            return 0;
        step = st;
    }
    return step;
}
/* an instruction before the loop l, for its checks of all rounds */
static int opt_before(Opt *o, int l, int op, int t, int a, int b)
{
    const OLoopB *L = &o->loop[l];
    const OI *p = &o->i[a], *q = &o->i[b];
    int was, v;
    if (op != O_GBOUND && p->op == O_KI && q->op == O_KI) {
        int64_t r = op == O_ADD ? p->imm + q->imm : op == O_SUB ? p->imm - q->imm : p->imm * q->imm;
        if (r >= INT32_MIN && r <= INT32_MAX)
            return opt_ki(o, T_INT, r);
    }
    if ((op == O_ADD || op == O_SUB) && q->op == O_KI && !q->imm)
        return a;
    if (op == O_ADD && p->op == O_KI && !p->imm)
        return b;
    o->cur_snap = L->psnap;
    was = o->ni;
    v = opt_pure(o, op, t, a, b, -1, 0, -1, FB_NOBND);
    if (o->ni > was) {
        o->i[v].fb = FB_NOBND;
        o->i[v].fbpc = L->pc;
    }
    return v;
}
/* An index that changes by the same number in each round goes from one end to the other: it is checked at both ends,
   before the loop. That is so for the int that the loop counts with and for all others, as the number of the rounds
   is known. */
static void opt_hoist_bounds(Opt *o)
{
    int l, i, k, n = o->ni;
    for (l = 0; l < o->nloop; l++) {
        const OLoopB *L = &o->loop[l];
        if (!L->counted || L->rel == OC_NE || (OFB(L->pc) & FB_NOBND))
            continue;
        o->cur = L->pib;
        o->pc = L->pc;
        for (i = 0; i < n && !o->bad; i++) {
            int off, w, first, last, step, lo, hi, len = o->i[i].b;
            /* the checks of the same index, and of ones that are next to it */
            if (o->i[i].op != O_GBOUND || o->rep[i] != i || opt_in_loop(o, o->i[len].bb, l) ||
                (w = opt_iv(o, o->i[i].a, L->hib, &off)) < 0)
                continue;
            step = w == L->iv ? L->step : L->step == 1 || L->step == -1 ? opt_step(o, l, w) : 0;
            if (!step)
                continue;
            lo = INT32_MAX;
            hi = INT32_MIN;
            for (k = i; k < n; k++) {
                OI *g = &o->i[k];
                if (g->op != O_GBOUND || o->rep[k] != k || g->b != len || !opt_in_loop(o, g->bb, l) ||
                    (L->counted == 2 && g->bb == L->hib) || opt_iv(o, g->a, L->hib, &off) != w)
                    continue;
                lo = min_int(lo, off);
                hi = max_int(hi, off);
                g->op = O_NOP;
                g->a = g->b = g->snap = -1;
            }
            if (lo > hi)
                continue;
            /* the value of the phi in the last round: x is at most at the end, and behind the latch the phi is
               one step on */
            first = o->pin[o->i[w].a];
            last = opt_before(o, l, O_ADD, T_INT, L->n, opt_ki(o, T_INT,
                (L->rel == OC_LT ? -1 : L->rel == OC_GT ? 1 : 0) - L->off + (L->counted == 1 ? L->step : 0)));
            if (w != L->iv) {
                int a = o->pin[o->i[L->iv].a], m = step < 0 ? -step : step;
                last = L->step > 0 ? opt_before(o, l, O_SUB, T_INT, last, a) : opt_before(o, l, O_SUB, T_INT, a, last);
                if (m > 1)
                    last = opt_before(o, l, O_MUL, T_INT, last, opt_ki(o, T_INT, m));
                last = opt_before(o, l, step < 0 ? O_SUB : O_ADD, T_INT, first, last);
            }
            opt_before(o, l, O_GBOUND, 0, opt_before(o, l, O_ADD, T_INT, first, opt_ki(o, T_INT, lo)), len);
            /* the first round of a loop that compares at its end is always there */
            if (L->counted == 1)
                opt_before(o, l, O_GBOUND, 0, opt_before(o, l, O_ADD, T_INT, first, opt_ki(o, T_INT, hi)), len);
            opt_before(o, l, O_GBOUND, 0, opt_before(o, l, O_ADD, T_INT, last, opt_ki(o, T_INT, step > 0 ? hi : lo)), len);
            if (step < 0 && L->counted == 2)
                opt_before(o, l, O_GBOUND, 0, opt_before(o, l, O_ADD, T_INT, first, opt_ki(o, T_INT, hi)), len);
            /* so the phi has a range. A loop that compares in its head has it there once more after the last round. */
            k = L->counted == 2 ? step : 0;
            o->i[w].lo = max_int64(o->i[w].lo, (int64_t)-lo + min_int(k, 0));
            o->i[w].hi = min_int64(o->i[w].hi, o->i[len].hi - 1 - hi + max_int(k, 0));
        }
    }
    for (i = n; i < o->ni; i++)
        o->rep[i] = i;
}
/* the range of the int that a loop counts with, in all rounds and after the last one */
static void opt_count_range(Opt *o, int v)
{
    int l;
    OI *p = &o->i[v];
    for (l = 0; l < o->nloop; l++) {
        const OLoopB *L = &o->loop[l];
        const OI *a, *n;
        if (!L->counted || L->iv != v || L->rel == OC_NE)
            continue;
        a = &o->i[o->pin[p->a]];
        n = &o->i[L->n];
        if (L->step > 0) {
            p->lo = max_int64(p->lo, a->lo);
            p->hi = min_int64(p->hi, max_int64(a->hi, n->hi - (L->rel == OC_LT) - L->off + L->step));
        } else {
            p->hi = min_int64(p->hi, a->hi);
            p->lo = max_int64(p->lo, min_int64(a->lo, n->lo + (L->rel == OC_GT) - L->off + L->step));
        }
    }
}
/* what the compare in the head says of the rest of the loop */
static void opt_count_body(Opt *o)
{
    int l, k;
    for (l = 0; l < o->nloop; l++) {
        const OLoopB *L = &o->loop[l];
        const OI *p;
        if (L->counted != 2 || L->rel == OC_NE)
            continue;
        p = &o->i[L->iv];
        /* the next value is not behind what an int can have */
        for (k = 1; k < p->b; k++) {
            OI *w = &o->i[o->pin[p->a + k]];
            if (w->bb == L->hib || w->op == O_PHI)
                continue;
            if (L->step > 0 ? o->i[L->n].hi - (L->rel == OC_LT) - L->off + L->step <= INT32_MAX :
                o->i[L->n].lo + (L->rel == OC_GT) - L->off + L->step >= INT32_MIN)
                w->flag |= OI_WRAP;
        }
    }
}

/* ranges: a value comes after what it is made of, but for phis */
static void opt_ranges(Opt *o)
{
    int i;
    for (i = 0; i < o->ni; i++) {
        OI *p = &o->i[i];
        const OI *a = p->a >= 0 ? &o->i[p->a] : NULL, *c = p->b >= 0 ? &o->i[p->b] : NULL;
        int64_t lo, hi;
        BOOL nz = TRUE;
        switch (p->op) {
        case O_PHI: opt_count_range(o, i); break;
        case O_AND:
            if (c->lo >= 0 || a->lo >= 0) {
                p->lo = 0;
                p->hi = c->lo < 0 ? a->hi : a->lo < 0 ? c->hi : min_int64(a->hi, c->hi);
            }
            break;
        case O_SHR:
            if (c->op == O_KI && (c->imm & 31)) {
                p->lo = 0;
                p->hi = a->lo >= 0 ? a->hi >> (c->imm & 31) : UINT32_MAX >> (c->imm & 31);
            }
            break;
        case O_SAR:
            if (c->op == O_KI) {
                p->lo = a->lo >> (c->imm & 31);
                p->hi = a->hi >> (c->imm & 31);
            }
            break;
        case O_SHL:
            if (c->op == O_KI && a->lo >= 0 && a->hi << (c->imm & 31) <= INT32_MAX) {
                p->lo = a->lo << (c->imm & 31);
                p->hi = a->hi << (c->imm & 31);
            }
            break;
        case O_OR: case O_XOR:
            if (c->op == O_KI && !c->imm) {
                p->lo = a->lo;
                p->hi = a->hi;
            } else if (a->lo >= 0 && c->lo >= 0) {
                p->lo = 0;
                p->hi = a->hi | c->hi ? (2ll << (63 - __builtin_clzll(a->hi | c->hi))) - 1 : 0;
            }
            break;
        case O_POS: p->lo = 0; p->hi = a->lo >= 0 ? a->hi : INT32_MAX; break;
        case O_IMOD: p->lo = 0; p->hi = c->hi > 0 ? c->hi - 1 : INT32_MAX; break;
        case O_ADD: case O_SUB: case O_MUL:
            if (p->op == O_ADD) {
                lo = a->lo + c->lo;
                hi = a->hi + c->hi;
            } else if (p->op == O_SUB) {
                lo = a->lo - c->hi;
                hi = a->hi - c->lo;
            } else {
                int64_t w = a->lo * c->lo, x = a->lo * c->hi, y = a->hi * c->lo, z = a->hi * c->hi;
                lo = min_int64(min_int64(w, x), min_int64(y, z));
                hi = max_int64(max_int64(w, x), max_int64(y, z));
                nz = (a->lo >= 0 && c->lo >= 0) || a->lo > 0 || c->lo > 0;
                if (nz)
                    p->flag |= OI_NZ;
            }
            if ((p->flag & OI_LOOSE) && nz && !((a->flag | c->flag) & OI_LOOSE) &&
                (!(p->flag & OI_WRAP) || (lo >= INT32_MIN && hi <= INT32_MAX)))
                p->flag &= ~OI_LOOSE;
            if ((p->flag & OI_WRAP) && (lo < INT32_MIN || hi > INT32_MAX))
                break;
            if (lo >= INT32_MIN && hi <= INT32_MAX) {
                p->lo = lo;
                p->hi = hi;
                p->flag |= OI_WRAP;
            } else {
                p->lo = max_int64(lo, INT32_MIN);
                p->hi = min_int64(hi, INT32_MAX);
            }
            break;
        case O_I2D: p->lo = a->lo; p->hi = a->hi; break;
        }
    }
}
/* Can a way out make the number v again? It does that from values that are exact, with up to two parts on the stack.
   The number of these. */
static int opt_again(Opt *o, int v, int *n)
{
    const OI *p = &o->i[v];
    int a, b;
    if (!(p->flag & OI_LOOSE))
        return 0;
    if (++*n > 12)
        return 99;
    a = opt_again(o, p->a, n);
    b = opt_again(o, p->b, n);
    return o->i[p->b].flag & OI_LOOSE ? o->i[p->a].flag & OI_LOOSE ? max_int(b, a + 1) : b : a;
}
/* Sums and products whose low bits alone are read need no check for an overflow, and a product that is only added to
   an int none for -0. A product must be exact as a double for that. When a way out needs such a number it makes it
   again, as a double. */
static void opt_loose(Opt *o)
{
    int i, k, muls = 0;
    BOOL more;
    for (i = 0; i < o->ni; i++) {
        OI *p = &o->i[i];
        p->lo0 = p->lo;
        p->hi0 = p->hi;
        p->keep = 0;
        muls += p->op == O_MUL;
        if ((p->op == O_ADD || p->op == O_SUB || p->op == O_MUL) && p->imm == 1)
            p->flag |= OI_WRAP | OI_NZ;
        else if (p->op != O_MUL)
            p->flag &= ~(OI_WRAP | OI_NZ);
    }
    opt_ranges(o);
    for (i = 0; i < o->npin; i++)
        o->i[o->pin[i]].keep = 1;
    for (i = 0; i < o->nib; i++) {
        if (o->ib[i].cond >= 0)
            o->i[o->ib[i].cond].keep = 1;
    }
 again:
    /* live: the low bits are enough */
    for (i = 0; i < o->ni; i++) {
        OI *p = &o->i[i];
        p->live = !p->keep && p->imm != 1 && (p->op == O_ADD || p->op == O_SUB);
        if (p->op == O_MUL && !p->keep && p->imm != 1 && muls < 200) {
            const OI *a = &o->i[p->a], *c = &o->i[p->b];
            p->live = (double)max_int64(-a->lo, a->hi) * (double)max_int64(-c->lo, c->hi) <= (double)(1ll << 46);
        }
    }
    for (more = TRUE; more; ) {
        more = FALSE;
        for (i = 0; i < o->ni; i++) {
            const OI *p = &o->i[i];
            const int arg[3] = { p->a, p->b, p->c };
            if (p->op == O_PHI || o->rep[i] != i || (p->op >= O_AND && p->op <= O_SAR) || p->op == O_NOT ||
                ((p->op == O_ADD || p->op == O_SUB) && (p->live || p->imm == 1)))
                continue;
            /* a store in an array of ints takes the low bits */
            for (k = 0; k < (p->op == O_STN && o->i[p->c].t == T_INT ? 2 : 3); k++) {
                if (arg[k] >= 0 && o->i[arg[k]].live) {
                    o->i[arg[k]].live = 0;
                    more = TRUE;
                }
            }
        }
    }
    /* 2: -0 is as good as 0 */
    for (i = 0; i < o->ni; i++) {
        OI *p = &o->i[i];
        if (p->op == O_MUL && !p->live && !p->keep && p->imm != 1)
            p->live = 2;
    }
    for (i = 0; i < o->ni; i++) {
        const OI *p = &o->i[i];
        const int arg[3] = { p->a, p->b, p->c };
        if (p->op == O_PHI || o->rep[i] != i || (p->op >= O_AND && p->op <= O_SAR) || p->op == O_NOT ||
            p->op == O_ICMP || p->op == O_GBOUND || ((p->op == O_ADD || p->op == O_SUB) && p->live))
            continue;
        for (k = 0; k < 3; k++) {
            if (arg[k] < 0 || o->i[arg[k]].live != 2)
                continue;
            if ((p->op == O_ADD && (k == 0 || o->i[p->a].live != 2)) || (p->op == O_SUB && k == 1 && o->i[p->a].live != 2))
                continue;
            o->i[arg[k]].live = 0;
        }
    }
    for (i = 0; i < o->ni; i++) {
        OI *p = &o->i[i];
        p->lo = p->lo0;
        p->hi = p->hi0;
        if ((p->op == O_ADD || p->op == O_SUB || p->op == O_MUL) && p->imm != 1)
            p->flag &= ~(OI_WRAP | OI_NZ | OI_LOOSE);
        if (p->live)
            p->flag |= OI_LOOSE | OI_NZ | (p->live == 1 ? OI_WRAP : 0);
        p->live = 0;
    }
    opt_ranges(o);
    o->nloose = 0;
    for (i = 0; i < o->nsnap_e; i++) {
        int v = o->se[i].v, n = 0;
        if (v < 0 || !(o->i[v].flag & OI_LOOSE))
            continue;
        k = opt_again(o, v, &n);
        if (k > 2) {
            o->i[v].keep = 1;
            goto again;
        }
        o->nloose = max_int(o->nloose, k);
    }
}

/* phis that are only another name, values that nothing reads, ints that cannot overflow */
/* a way out needs the number v, or what it is made of */
static void opt_exact(Opt *o, int v, int16_t *work, int *n)
{
    OI *p = &o->i[v];
    if (v < 0)
        return;
    if (p->flag & OI_LOOSE) {
        opt_exact(o, p->a, work, n);
        opt_exact(o, p->b, work, n);
        return;
    }
    p->uses++;
    if (!p->live) {
        p->live = 1;
        work[(*n)++] = v;
    }
}
static void opt_clean(Opt *o)
{
    int i, k, n, b;
    BOOL more = TRUE;
    int16_t *work = o->work;
    for (i = 0; i < o->ni; i++)
        o->rep[i] = i;
    while (more) {
        more = FALSE;
        for (i = 0; i < o->ni; i++) {
            int same = -1;
            if (o->i[i].op != O_PHI || o->rep[i] != i)
                continue;
            for (k = 0; k < o->i[i].b; k++) {
                int w = opt_rep(o, o->pin[o->i[i].a + k]);
                if (w == i || w == same)
                    continue;
                if (same >= 0)
                    break;
                same = w;
            }
            if (k == o->i[i].b && same >= 0) {
                o->rep[i] = same;
                more = TRUE;
            }
        }
    }
    for (i = 0; i < o->ni; i++) {
        OI *p = &o->i[i];
        if (p->op == O_PHI)
            continue;
        p->a = opt_rep(o, p->a);
        p->b = opt_rep(o, p->b);
        p->c = opt_rep(o, p->c);
    }
    for (i = 0; i < o->npin; i++)
        o->pin[i] = opt_rep(o, o->pin[i]);
    for (i = 0; i < o->nsnap_e; i++)
        o->se[i].v = opt_rep(o, o->se[i].v);
    for (i = 0; i < o->nib; i++)
        o->ib[i].cond = opt_rep(o, o->ib[i].cond);
    opt_counted(o);
    opt_hoist_bounds(o);
    opt_loose(o);
    opt_count_body(o);
    /* what is read */
    n = 0;
#define NEEDS(v) opt_exact(o, v, work, &n)
#define NEED(v) do { int v_ = (v); if (v_ >= 0) { o->i[v_].uses++; \
        if (!o->i[v_].live) { o->i[v_].live = 1; work[n++] = v_; } } } while (0)
    for (b = 0; b < o->nib; b++) {
        if (!o->ib[b].made)
            continue;
        for (i = o->ib[b].first; i >= 0; i = o->i[i].next) {
            OI *p = &o->i[i];
            if ((p->op == O_ADD || p->op == O_SUB) && (p->flag & OI_WRAP))
                p->snap = -1;
            if (p->op == O_MUL && (p->flag & OI_WRAP) && (p->flag & OI_NZ))
                p->snap = -1;
            if (p->op == O_POS && o->i[p->a].lo >= 0)
                p->snap = -1;
            /* a load checks the type, and a test that is known by the type (an object is true) does not read it */
            if (opt_is_guard(p->op) || p->op == O_STV || p->op == O_STN || p->op == O_STR || p->op == O_PUSH ||
                p->op == O_LDV || p->op == O_NN)
                NEED(i);
        }
        NEED(o->ib[b].cond);
        for (k = 0; k < 2; k++) {
            int t = k ? o->ib[b].f : o->ib[b].t;
            if (t < 0 && (k == 0 || o->ib[b].cond >= 0)) {
                const OSnap *s = &o->snap[~t];
                int e;
                for (e = 0; e < s->n; e++)
                    NEEDS(o->se[s->start + e].v);
            }
        }
    }
    for (k = 0; k < o->nloop; k++) {
        const OSnap *s = &o->snap[o->loop[k].hsnap];
        if (!o->ib[o->loop[k].hib].made)
            continue;
        for (i = 0; i < s->n; i++)
            NEEDS(o->se[s->start + i].v);
    }
    while (n) {
        const OI *p = &o->i[work[--n]];
        if (p->op == O_PHI) {
            for (k = 0; k < p->b; k++)
                NEED(o->pin[p->a + k]);
            continue;
        }
        NEED(p->a);
        NEED(p->b);
        NEED(p->c);
        if (p->snap >= 0) {
            const OSnap *s = &o->snap[p->snap];
            for (k = 0; k < s->n; k++)
                NEEDS(o->se[s->start + k].v);
        }
    }
#undef NEED
#undef NEEDS
    for (i = 0; i < o->ni; i++) {
        if (o->rep[i] != i)
            o->i[i].live = 0;
    }
}

/* ---- registers ---- */

static BOOL opt_has_reg(const OI *p)
{
    return p->live && !p->fused && p->t && p->op != O_KI && p->op != O_KU && p->op != O_KO && p->t != T_UNDEF && p->t != T_NULL;
}
static void opt_use_at(Opt *o, int v, int pos, float w)
{
    if (v < 0)
        return;
    if (o->i[v].fused) {
        opt_use_at(o, o->i[v].a, pos, w);
        opt_use_at(o, o->i[v].b, pos, w);
        return;
    }
    if (pos > o->to[v])
        o->to[v] = pos;
    o->weight[v] += w;
}
static void opt_use_exact(Opt *o, int v, int pos, float w)
{
    if (v >= 0 && (o->i[v].flag & OI_LOOSE)) {
        opt_use_exact(o, o->i[v].a, pos, w);
        opt_use_exact(o, o->i[v].b, pos, w);
    } else {
        opt_use_at(o, v, pos, w);
    }
}
static void opt_use_snap(Opt *o, int snap, int pos)
{
    int i;
    if (snap < 0)
        return;
    for (i = 0; i < o->snap[snap].n; i++)
        opt_use_exact(o, o->se[o->snap[snap].start + i].v, pos, 0.01f);
}
static void opt_live_exact(Opt *o, int v, uint64_t *now)
{
    if (v < 0)
        return;
    if (o->i[v].fused || (o->i[v].flag & OI_LOOSE)) {
        opt_live_exact(o, o->i[v].a, now);
        opt_live_exact(o, o->i[v].b, now);
    } else {
        OB_SET(now, v);
    }
}
/* which instructions write their result before a check that can fail */
static BOOL opt_early(const OI *p) { return p->snap >= 0 && (p->op == O_ADD || p->op == O_SUB); }

static void opt_allocate(Opt *o)
{
    int i, b, k, pos = 0, words = (o->ni + 63) / 64, n = 0;
    BOOL more = TRUE;
    int16_t *order = o->work;
    int16_t gowner[16], xowner[16];
    uint64_t *live = o->vlive;
    /* a compare right before its branch is a part of it */
    for (b = 0; b < o->nib; b++) {
        OIB *B = &o->ib[b];
        if (B->made && B->cond >= 0 && o->i[B->cond].uses == 1 && o->i[B->cond].bb == b &&
            (o->i[B->cond].op == O_ICMP || o->i[B->cond].op == O_FCMP || o->i[B->cond].op == O_TRUTH))
            o->i[B->cond].fused = 1;
    }
    memset(live, 0, 8ul * words * o->nib);
#define VLIVE(v) do { int w_ = (v); if (w_ >= 0) { if (o->i[w_].fused) { \
        int x_ = o->i[w_].a, y_ = o->i[w_].b; OB_SET(now, x_); if (y_ >= 0) OB_SET(now, y_); } else OB_SET(now, w_); } } while (0)
#define VSNAP(s) do { int s_ = (s), q_; for (q_ = 0; s_ >= 0 && q_ < o->snap[s_].n; q_++) \
        opt_live_exact(o, o->se[o->snap[s_].start + q_].v, now); } while (0)
    while (more) {
        more = FALSE;
        for (b = o->nib - 1; b >= 0; b--) {
            OIB *B = &o->ib[b];
            uint64_t now[(OPT_INS + 63) / 64];
            int16_t *list = o->list;
            if (!B->made)
                continue;
            memset(now, 0, 8 * words);
            for (k = 0; k < (B->cond >= 0 ? 2 : 1); k++) {
                int t = k ? B->f : B->t, e, m = 0;
                if (t < 0) {
                    VSNAP(~t);
                    continue;
                }
                for (i = 0; i < words; i++)
                    now[i] |= live[t * words + i];
                for (e = 0; e < o->nedge; e++) {
                    if (o->edge[e].to != t)
                        continue;
                    if (o->edge[e].from == b)
                        break;
                    m++;
                }
                for (i = o->ib[t].first; i >= 0; i = o->i[i].next) {
                    if (o->i[i].op == O_PHI && o->i[i].live)
                        VLIVE(o->pin[o->i[i].a + m]);
                }
            }
            if (B->cond >= 0)
                VLIVE(B->cond);
            for (i = B->first, k = 0; i >= 0; i = o->i[i].next)
                list[k++] = i;
            while (k > 0) {
                const OI *p = &o->i[i = list[--k]];
                OB_CLR(now, i);
                if (!p->live || p->op == O_PHI || p->fused)
                    continue;
                VLIVE(p->a);
                VLIVE(p->b);
                VLIVE(p->c);
                VSNAP(p->snap);
            }
            if (B->head)
                VSNAP(o->loop[B->loop].hsnap);
            for (i = B->first; i >= 0; i = o->i[i].next) {
                if (o->i[i].op == O_PHI)
                    OB_CLR(now, i);
            }
            if (memcmp(now, &live[b * words], 8 * words)) {
                memcpy(&live[b * words], now, 8 * words);
                more = TRUE;
            }
        }
    }
#undef VLIVE
#undef VSNAP
    for (i = 0; i < o->ni; i++) {
        o->from[i] = INT32_MAX;
        o->to[i] = -1;
        o->weight[i] = 0;
        o->reg[i] = -1;
    }
    for (b = 0; b < o->nib; b++) {
        OIB *B = &o->ib[b];
        float w = 1;
        if (!B->made)
            continue;
        for (k = B->loop; k >= 0; k = o->loop[k].parent)
            w *= 8;
        pos += 2;
        B->start = pos;
        for (i = 0; i < o->ni; i++) {
            if (!OB_GET(&live[b * words], i))
                continue;
            o->from[i] = min_int(o->from[i], pos);
            o->to[i] = max_int(o->to[i], pos);
        }
        if (B->head)
            opt_use_snap(o, o->loop[B->loop].hsnap, pos + 1);
        for (i = B->first; i >= 0; i = o->i[i].next) {
            OI *p = &o->i[i];
            if (!p->live || p->fused)
                continue;
            if (p->op == O_PHI) {
                o->from[i] = min_int(o->from[i], B->start);
                o->to[i] = max_int(o->to[i], B->start);
                o->weight[i] += w;
                continue;
            }
            pos += 2;
            opt_use_at(o, p->a, pos, w);
            opt_use_at(o, p->b, pos + (opt_early(p) ? 1 : 0), w);
            opt_use_at(o, p->c, pos, w);
            opt_use_snap(o, p->snap, pos);
            if (opt_early(p)) {
                int q;
                for (q = 0; q < o->snap[p->snap].n; q++) {
                    int v = o->se[o->snap[p->snap].start + q].v;
                    if (v != p->a || (o->i[v].flag & OI_LOOSE))
                        opt_use_exact(o, v, pos + 1, 0);
                }
            }
            o->from[i] = min_int(o->from[i], pos);
            o->to[i] = max_int(o->to[i], pos);
            o->weight[i] += w;
        }
        pos += 2;
        B->end = pos;
        if (B->cond >= 0 && o->i[B->cond].fused && B->loop >= 0 && o->loop[B->loop].counted &&
            o->loop[B->loop].cb == b) {
            opt_use_at(o, o->loop[B->loop].x, pos, w);
            opt_use_at(o, o->loop[B->loop].n, pos, 0.1f);
            if (o->loop[B->loop].counted == 2)
                opt_use_snap(o, o->loop[B->loop].hsnap, pos);
        } else if (B->cond >= 0) {
            opt_use_at(o, B->cond, pos, w);
        }
        for (k = 0; k < (B->cond >= 0 ? 2 : 1); k++) {
            int t = k ? B->f : B->t, e, m = 0;
            if (t < 0) {
                opt_use_snap(o, ~t, pos);
                continue;
            }
            for (i = 0; i < o->ni; i++) {
                if (OB_GET(&live[t * words], i))
                    opt_use_at(o, i, pos + 1, 0);
            }
            for (e = 0; e < o->nedge; e++) {
                if (o->edge[e].to != t)
                    continue;
                if (o->edge[e].from == b)
                    break;
                m++;
            }
            for (i = o->ib[t].first; i >= 0; i = o->i[i].next) {
                if (o->i[i].op == O_PHI && o->i[i].live)
                    opt_use_at(o, o->pin[o->i[i].a + m], pos, w);
            }
        }
    }
    for (i = 0; i < o->ni; i++) {
        if (opt_has_reg(&o->i[i]) && o->to[i] >= 0)
            order[n++] = i;
    }
    /* by where they start */
    for (i = 1; i < n; i++) {
        int v = order[i];
        for (k = i - 1; k >= 0 && o->from[order[k]] > o->from[v]; k--)
            order[k + 1] = order[k];
        order[k + 1] = v;
    }
    memset(gowner, -1, sizeof(gowner));
    memset(xowner, -1, sizeof(xowner));
    for (i = 0; i < n; i++) {
        int v = order[i], r, hint = -1, best = -1;
        BOOL x = o->i[v].t == T_F64;
        int16_t *own = x ? xowner : gowner;
        uint32_t all = x ? OR_XMMS : OR_GPRS;
        const OI *p = &o->i[v];
        for (r = 0; r < 16; r++) {
            if (own[r] >= 0 && o->to[own[r]] <= o->from[v])
                own[r] = -1;
        }
        /* a phi and what comes to it, in the same one */
        if (p->op == O_PHI) {
            for (k = 0; k < p->b && hint < 0; k++) {
                int w = o->pin[p->a + k];
                if (o->reg[w] >= 0 && o->reg[w] < 32)
                    hint = o->reg[w];
            }
        } else {
            int q, e;
            /* the next phi that reads it */
            for (e = 0; e < o->npin && hint < 0; e++) {
                if (o->pin[e] != v)
                    continue;
                for (q = 0; q < o->ni; q++) {
                    if (o->i[q].op == O_PHI && o->i[q].live && o->rep[q] == q && e >= o->i[q].a &&
                        e < o->i[q].a + o->i[q].b && o->reg[q] >= 0 && o->reg[q] < 32)
                        hint = o->reg[q];
                }
            }
            if (hint < 0 || own[hint] >= 0) {
                int w = p->a >= 0 ? p->a : -1;
                if (w >= 0 && (o->i[w].t == T_F64) == x && o->reg[w] >= 0 && o->reg[w] < 32)
                    hint = o->reg[w];
            }
        }
        if (hint >= 0 && (all >> hint & 1) && own[hint] < 0) {
            best = hint;
        } else {
            for (r = 15; r >= 0 && best < 0; r--) {
                if ((all >> r & 1) && own[r] < 0)
                    best = r;
            }
        }
        if (best < 0) {
            /* the one that is read the least goes to the stack */
            float w = o->weight[v] / (o->to[v] - o->from[v] + 4);
            for (r = 0; r < 16; r++) {
                int q = own[r];
                float y;
                if (!(all >> r & 1))
                    continue;
                y = o->weight[q] / (o->to[q] - o->from[q] + 4);
                if (y < w) {
                    w = y;
                    best = r;
                }
            }
            k = best < 0 ? v : own[best];
            o->reg[k] = 32;
            o->spill[k] = o->nspill++;
            if (best < 0)
                continue;
        }
        own[best] = v;
        o->reg[v] = best;
    }
    for (i = 0; i < o->nloop; i++) {
        OLoopB *L = &o->loop[i];
        L->site = -1;
        if (L->counted && !o->i[o->ib[L->cb].cond].fused)
            L->counted = 0;
        if (L->counted)
            L->lim = o->nspill++;
    }
    o->nspill += o->nloose;
}

#include "regvm-opt-x64.h"

/* ---- the start ---- */

static OInfo *opt_info(Jit *j, uint32_t pc)
{
    OInfo *i;
    for (i = j->f->opt; i; i = i->next) {
        if (i->pc == pc)
            return i;
    }
    i = jit_alloc(j, sizeof(*i));
    if (j->failed)
        return NULL;
    memset(i, 0, sizeof(*i));
    i->pc = pc;
    i->next = j->f->opt;
    j->f->opt = i;
    return i;
}

#ifdef JIT_STATS
static void opt_say(Jit *j, Opt *o, uint32_t pc, int n)
{
    char b[300];
    if (!real_env("JOPT"))
        return;
    real_puts(b, snprintf(b, sizeof(b), "opt %s:%d %s %s at %d %s, %d values %d blocks %d loops, %d on the stack, try %d\n",
                          JS_AtomToCString(j->ctx, j->f->rf->b->func_name), (int)pc, o->bad ? "refused:" : "made",
                          o->bad ? o->bad : "", (int)o->bad_pc, o->bad ? o->ops ? JS_RegvmOpName(o->ops[o->bad_pc]) : "" : "",
                          o->ni, o->nib, o->nloop, o->nspill, n));
    if (jit_num(real_env("JOPT"), 0) > 2) {
        /* the register code, and the slots that are temps and alive at the start */
        int i, k;
        uint32_t p;
        OD d;
        for (i = 0; i < o->nbb; i++) {
            real_puts(b, snprintf(b, sizeof(b), " block %d%s%s to %d %d live", i, o->bb[i].in ? "" : " out",
                                  o->bb[i].seen ? "" : " unseen", o->bb[i].s[0], o->bb[i].s[1]));
            for (k = 0; k < o->ns; k++) {
                if (OB_GET(&o->live[i * o->words], k))
                    real_puts(b, snprintf(b, sizeof(b), " %d%s", k, opt_fr(o, o->bb[i].pc)->tmp[k] ? "t" : ""));
            }
            real_puts("\n", 1);
            for (p = o->bb[i].pc; p < o->bb[i].end; p += d.len) {
                opt_decode(o, p, &d);
                real_puts(b, snprintf(b, sizeof(b), "  %d %s", (int)p, JS_RegvmOpName(o->ops[p])));
                for (k = 0; k < d.nd; k++)
                    real_puts(b, snprintf(b, sizeof(b), " >%d", d.d[k]));
                for (k = 0; k < d.nu; k++)
                    real_puts(b, snprintf(b, sizeof(b), " %d", d.u[k]));
                real_puts(b, snprintf(b, sizeof(b), " [%d,%d)%s\n", d.from, d.to, d.all ? " all" : ""));
            }
        }
    }
    if (!o->bad && jit_num(real_env("JOPT"), 0) > 1) {
        /* the code, for a disassembler */
        uint32_t i, k;
        for (k = 0; k < 2; k++) {
            uint32_t from = k ? o->cold : o->l->v.addr, to = (k ? j->cold_p : j->p) - j->buf;
            real_puts(b, snprintf(b, sizeof(b), "OPTHEX %x ", (unsigned)from));
            for (i = from; i < to; i++)
                real_puts(b, snprintf(b, sizeof(b), "%02x", j->buf[i]));
            real_puts("\n", 1);
        }
    }
}
#endif

/* compiles the loop at pc for the state now. FALSE: refused. */
static BOOL opt_compile(Jit *j, uint32_t pc, OInfo *info)
{
    Opt *o;
    JFunc *f = j->f;
    size_t size;
    int i, k, round;
    const uint64_t *live;
    uint64_t used[(OPT_SLOTS + 63) / 64];
    BOOL ok = FALSE;
    int ns = f->rf->fofs + f->rf->fsize, words = (OPT_SLOTS + 63) / 64;
    OD d;
    OFrame *fr;
    if (ns > OPT_SLOTS || f->rf->code_len > 30000 || f->rf->b->func_kind != JS_FUNC_NORMAL || f->rf->hosted ||
        jit_fault()) {
        return FALSE;
    }
#ifdef JIT_STATS
    {
        /* JLIM=n: only the first n loops, to find the one that is wrong */
        static int made;
        if (real_env("JLIM") && made++ >= jit_num(real_env("JLIM"), 0))
            return FALSE;
    }
#endif
    size = sizeof(*o) + 2 * (f->rf->code_len + OPT_INLINED + 8) + 8ul * words * OPT_BBS + 2ul * OPT_SLOTS * OPT_IBS +
        8ul * ((OPT_INS + 63) / 64) * OPT_IBS;
    o = __builtin_malloc(size);
    if (!o)
        return FALSE;
    memset(o, 0, sizeof(*o));
    o->j = j;
    o->f = f;
    o->func = j->func;
    o->h = pc;
    o->words = words;
    o->live = (uint64_t *)(o + 1);
    o->vlive = o->live + words * OPT_BBS;
    o->est = (int16_t *)(o->vlive + ((OPT_INS + 63) / 64) * OPT_IBS);
    o->mark = (uint8_t *)(o->est + OPT_SLOTS * OPT_IBS);
    o->ops = o->mark + f->rf->code_len + OPT_INLINED + 8;
    memcpy(o->ops, f->ops, f->rf->code_len);
    o->len = f->rf->code_len;
    fr = &o->fr[0];
    o->nfr = 1;
    fr->f = f;
    fr->seen = f->seen;
    if (f->up) {
        const JFunc *g = f->rf->jit;
        fr->seen = g && (g->seen[0] || g->made[0]) ? g->seen : NULL;
        fr->made = g ? g->made : NULL;
    }
    fr->up = -1;
    fr->catches = opt_catches(f->rf);
    fr->len = o->len;
    fr->base = f->rf->fofs;
    fr->top = ns;
    for (i = fr->base; i < OPT_SLOTS; i++)
        fr->tmp[i] = i < fr->base + f->rf->temp0 || i >= ns ? 2 : 1;
 again:
    /* with the functions that it is known to call */
    o->replan = FALSE;
    o->ns = ns;
    for (i = 1; i < o->nfr; i++)
        o->ns = max_int(o->ns, o->fr[i].top);
    o->nbb = o->nloop = 0;
    o->odd = FALSE;
    memset(o->live, 0, 8ul * words * OPT_BBS);
    memset(o->mark, 0, o->len);
    memset(o->loop, 0, sizeof(o->loop));
    memset(o->wide, 0, sizeof(o->wide));
    memset(o->etype, 0, sizeof(o->etype));
    memset(o->need, 0, sizeof(o->need));
    if (!opt_blocks(o))
        goto done;
    o->sure = TRUE;
    opt_liveness(o);
    memcpy(o->old, &o->live[opt_bb_at(o, pc) * words], sizeof(o->old));
    memset(o->live, 0, 8ul * words * OPT_BBS);
    o->sure = FALSE;
    opt_liveness(o);
    if (!opt_loops(o))
        goto done;
    for (i = 0; i < ns; i++) {
        if (o->fr[0].tmp[i] == 1 && opt_bit(o->loop[0].defs, i) && !opt_bit(o->old, i) &&
            opt_bit(&o->live[opt_bb_at(o, pc) * words], i)) {
            opt_refuse(o, "a temp that can be alive");
            goto done;
        }
    }
    /* the types of what the loop reads */
    live = &o->live[opt_bb_at(o, pc) * words];
    memset(used, 0, sizeof(used));
    k = 0;
    for (i = 0; i < o->nrpo; i++) {
        uint32_t p;
        for (p = o->bb[o->rpo[i]].pc; p < o->bb[o->rpo[i]].end; p += d.len) {
            int op = o->ops[p], n;
            opt_decode(o, p, &d);
            for (n = 0; n < d.nu; n++)
                OB_SET(used, d.u[n]);
            for (n = d.from; n < d.to; n++)
                OB_SET(used, n);
            for (n = 0; n < d.nd; n++)
                OB_SET(used, d.d[n]);
            k |= (op >= RV_GETVR && op <= RV_GETVRL) || op == RV_GETVAR || op == RV_GETVARU || op == RV_GETVRC ||
                op == RV_PUTVR || op == RV_SETVR || op == RV_SETVRK || op == RV_PUTVAR || op == RV_PUTVRC;
            if (p >= f->rf->code_len)
                k &= 2;
            k |= (k & 1) << 1;
        }
    }
    if (k && !jit_fun(j)) {
        opt_refuse(o, "many functions");
        goto done;
    }
    for (i = 0; i < ns; i++) {
        int t;
        if (!opt_bit(live, i) || !opt_bit(used, i) || i >= ns || o->fr[0].tmp[i] == 2)
            continue;
        t = jit_need(j, j->lo + i);
        if (t > 0) {
            o->etype[i] = t;
            o->need[i] = 1;
        }
    }
    for (round = 0; round < 12; round++) {
        ok = opt_build(o);
        if (o->replan)
            goto again;
        if (ok || !o->again)
            break;
    }
    if (!ok) {
        opt_refuse(o, "types");
        goto done;
    }
    opt_clean(o);
    o->nspill = 0;
    opt_allocate(o);
    ok = opt_code(o, info);
 done:
#ifdef JIT_STATS
    opt_say(j, o, pc, info->tries);
#endif
    __builtin_free(o);
    return ok;
}

/* the compilation in progress is thrown away */
static void opt_undo(Jit *j)
{
    if (j->onew)
        j->onew->info->loops = j->onew->next;
    if (j->ogen)
        *j->ogen = 0;
    j->onew = NULL;
    j->ogen = NULL;
}
/* code starts here for the head of a loop: for who comes with nothing known */
static void opt_gen(Jit *j, uint32_t pc)
{
    static const JV zero;
    int i;
    if (j->f->up || j->f->gen[pc])
        return;
    for (i = 0; i < j->total; i++) {
        if (memcmp(&j->v[i], &zero, sizeof(JV)))
            return;
    }
    j->ogen = &j->f->gen[pc];
    *j->ogen = j->p - j->buf;
}

/* The code for the head of a loop at pc. TRUE: it is complete. */
static BOOL opt_at(Jit *j, uint32_t pc)
{
    OInfo *info;
    OLoop *l, *best = NULL;
    JFunc *root = j->f;
    int n = 0, loss = 0, k;
    while (root->up)
        root = root->up;
    if (!root->hot || j->depth || j->f->rf->hosted || jit_vcalls(j))
        return FALSE;
    info = opt_info(j, pc);
    if (!info || info->refused)
        return FALSE;
    if (j->nv > 1 && !j->f->rf->var_ref_count) {
        /* the loop reads real objects: they are made once, before it */
        jit_vall(j);
        jit_normal(j);
        for (k = 0; jit_each(j, &k); k++)
            j->v[k].n = 0;
    }
    for (l = info->loops; l; l = l->next) {
        if (l->dead)
            continue;
        n++;
        k = jit_loss(j, l->v.s);
        if (k >= 0 && (!best || k < loss)) {
            best = l;
            loss = k;
        }
    }
    if (best) {
        opt_gen(j, pc);
        jit_go(j, &best->v);
        return TRUE;
    }
    if (n >= OPT_STATES || info->tries >= OPT_TRIES)
        return FALSE;
    if (!j->now) {
        /* with the values that it starts with */
        int c;
        if (info->waits++ > 200) {
            info->refused = 1;
            return FALSE;
        }
        c = jit_later(j, pc);
        jit_jmp(j, c);
        return TRUE;
    }
    info->tries++;
    {
        uint32_t *old = j->ogen;
        opt_gen(j, pc);
        if (opt_compile(j, pc, info))
            return TRUE;
        /* jit_version sets it */
        if (j->ogen && j->ogen != old) {
            *j->ogen = 0;
            j->ogen = old;
        }
    }
    if (!j->failed)
        info->refused = 1;
    return FALSE;
}

/* the exit x of a loop is reached for the first time */
static void opt_failed(Jit *j, const OExit *x)
{
    OInfo *info = x->l->info;
    OLoop **l;
    if (x->l->dead)
        return;
    if (x->fb == FB_GIVE_UP)
        info->refused = 1;
    else if (info->tries >= OPT_TRIES && !x->start)
        return; /* but one that leads to the start would come here again and again */
    else
        *opt_fb(j, x->rf, x->pc) |= x->fb;
    x->l->dead = 1;
    for (l = &info->loops; *l && *l != x->l; l = &(*l)->next)
        ;
    if (*l)
        *l = x->l->next;
    {
        uint8_t *p = j->p;
        j->p = JIT_AT(j, x->l->v.addr);
        e_jmp_to(j, x->l->again);
        e_flush(j, x->l->v.addr, 5);
        j->p = p;
    }
}

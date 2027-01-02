/* qjs: the assembler of the JIT for amd64 and what the compiler does with registers, see
   regvm-jit.h. */

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };

/* The registers have a role, which the rest of the compiler uses:
   - JR_F is F, JR_RT the runtime and JR_SF the JSStackFrame of the run. JR_SP is the machine stack.
   - JR_X and JR_Y are scratch, and so are the double registers 0 and 1. Some functions here change
     JR_X too, which they say. A call of a C function gives its result in JR_X.
   - JR_A0 to JR_A4 are the arguments of a C function. JR_A3 is JR_Y.
   - Machine code returns a value in JR_X and its tag in JR_TAG, which is JR_A2.
   - JR_GPRS and JR_XMMS are the registers that hold values. A C function keeps JR_SAVED of them.
   All have numbers below 16. regvm-jit-a64.h has the same functions for arm64. */
#define JR_F RBX
#define JR_RT R12
#define JR_SF R13
#define JR_SP RSP
#define JR_X RAX
#define JR_Y RCX
#define JR_TAG RDX
#define JR_A0 RDI
#define JR_A1 RSI
#define JR_A2 RDX
#define JR_A3 RCX
#define JR_A4 R8
#define JR_GPRS (1u << RBP | 1u << R14 | 1u << R15 | 1u << RDX | 1u << RSI | 1u << RDI | \
                 1u << R8 | 1u << R9 | 1u << R10 | 1u << R11)
#define JR_SAVED (1u << RBP | 1u << R14 | 1u << R15)
#define JR_XMMS 0xfffcu
/* how far a block can be from the first one */
#define JR_REACH (INT32_MAX / 2)

/* The conditions for a jump. The opposite of cc is cc ^ 1. CC_F* are for e_ucomi: they are false when
   a number is NaN, and their opposite is true. CC_E and CC_NE after e_ucomi need a look at CC_P,
   which is for NaN. CC_MUL_O is for e_mul and e_muli. */
enum { CC_O, CC_NO, CC_B, CC_AE, CC_E, CC_NE, CC_BE, CC_A, CC_S, CC_NS, CC_P, CC_NP, CC_L, CC_GE,
       CC_LE, CC_G, CC_FGT = CC_A, CC_FGE = CC_AE, CC_MUL_O = CC_O };

static force_inline void e1(Jit *j, int b) { *j->p++ = b; }
static force_inline void e4(Jit *j, uint32_t v) { memcpy(j->p, &v, 4); j->p += 4; }
static force_inline void e8(Jit *j, uint64_t v) { memcpy(j->p, &v, 8); j->p += 8; }

/* prefix, REX and opcode. An opcode above 0xff has the byte 0x0f before it. */
static void e_op(Jit *j, int pfx, int w, int op, int reg, int index, int rm)
{
    int rex = (w ? 8 : 0) | (reg & 8) >> 1 | (index & 8) >> 2 | (rm & 8) >> 3;
    if (pfx)
        e1(j, pfx);
    if (rex)
        e1(j, 0x40 | rex);
    if (op > 0xff)
        e1(j, 0x0f);
    e1(j, op & 0xff);
}

static void e_rr(Jit *j, int pfx, int w, int op, int reg, int rm)
{
    e_op(j, pfx, w, op, reg, 0, rm);
    e1(j, 0xc0 | (reg & 7) << 3 | (rm & 7));
}

/* reg, [base + index + disp], no index when it is negative */
static void e_rmx(Jit *j, int pfx, int w, int op, int reg, int base, int index, int32_t disp)
{
    int mod = disp == 0 && (base & 7) != RBP ? 0 : disp == (int8_t)disp ? 1 : 2;
    e_op(j, pfx, w, op, reg, index < 0 ? 0 : index, base);
    if (index >= 0 || (base & 7) == RSP) {
        e1(j, mod << 6 | (reg & 7) << 3 | 4);
        e1(j, (index < 0 ? 4 : index & 7) << 3 | (base & 7));
    } else {
        e1(j, mod << 6 | (reg & 7) << 3 | (base & 7));
    }
    if (mod == 1)
        e1(j, disp);
    else if (mod == 2)
        e4(j, disp);
}
#define e_rm(j, pfx, w, op, reg, base, disp) e_rmx(j, pfx, w, op, reg, base, -1, disp)

/* moves of 64 bits with w, else of 32 bits, where a load sets the others to zero. index: a register,
   or -1. None of them changes the flags. */
#define e_load(j, w, r, base, disp) e_rm(j, 0, w, 0x8b, r, base, disp)
#define e_loadx(j, w, r, base, index, disp) e_rmx(j, 0, w, 0x8b, r, base, index, disp)
#define e_store(j, w, r, base, disp) e_rm(j, 0, w, 0x89, r, base, disp)
#define e_storex(j, w, r, base, index, disp) e_rmx(j, 0, w, 0x89, r, base, index, disp)
#define e_lea(j, w, r, base, disp) e_rm(j, 0, w, 0x8d, r, base, disp)
/* the memory at base + disp is needed soon. Any address will do. */
#define e_prefetch(j, base, disp) e_rm(j, 0, 0, 0x118, 1, base, disp)

/* the ALU ops as reg, r/m and as the number of the immediate forms. The flags are for ADD, SUB, AND,
   CMP and TEST only: for signed and unsigned numbers after ADD, SUB and CMP, and for the sign and
   zero after AND and TEST (CC_E, CC_S, CC_L, CC_LE and their opposites). */
#define X_ADD 0x03
#define X_OR 0x0b
#define X_AND 0x23
#define X_SUB 0x2b
#define X_XOR 0x33
#define X_CMP 0x3b
#define X_TEST 0x85
#define X_NUM(op) ((op) >> 3)

static void e_movi(Jit *j, int r, uint64_t v)
{
    if (v == 0) {
        e_rr(j, 0, 0, X_XOR, r, r);
    } else if (v == (uint32_t)v) {
        if (r & 8)
            e1(j, 0x41);
        e1(j, 0xb8 | (r & 7));
        e4(j, v);
    } else if (v == (uint64_t)(int32_t)v) {
        e_rr(j, 0, 1, 0xc7, 0, r);
        e4(j, v);
    } else {
        e1(j, 0x48 | (r & 8) >> 3);
        e1(j, 0xb8 | (r & 7));
        e8(j, v);
    }
}
/* the same without a change of the flags */
static void e_mov32(Jit *j, int r, uint32_t v)
{
    if (r & 8)
        e1(j, 0x41);
    e1(j, 0xb8 | (r & 7));
    e4(j, v);
}
#define e_movp(j, r, p) e_movi(j, r, (uintptr_t)(p))
#define e_mov(j, w, d, s) e_rr(j, 0, w, 0x8b, d, s)
/* r op= s */
#define e_alu(j, w, op, r, s) e_rr(j, 0, w, op, r, s)
/* r |= s, with the flags for the sign and zero of 32 bits */
#define e_or_test(j, r, s) e_rr(j, 0, 0, X_OR, r, s)
/* compares r with memory */
#define e_cmpm(j, w, r, base, disp) e_rm(j, 0, w, X_CMP, r, base, disp)

static void e_alui(Jit *j, int w, int op, int r, int32_t v)
{
    e_rr(j, 0, w, v == (int8_t)v ? 0x83 : 0x81, X_NUM(op), r);
    if (v == (int8_t)v)
        e1(j, v);
    else
        e4(j, v);
}
/* compares r with the low half of an address */
static void e_cmp_id(Jit *j, int r, uint32_t id)
{
    e_rr(j, 0, 0, 0x81, 7, r);
    e4(j, id);
}
/* op is X_CMP, or X_ADD or X_SUB, which change the memory */
static void e_alumi(Jit *j, int w, int op, int base, int index, int32_t disp, int32_t v)
{
    e_rmx(j, 0, w, v == (int8_t)v ? 0x83 : 0x81, X_NUM(op), base, index, disp);
    if (v == (int8_t)v)
        e1(j, v);
    else
        e4(j, v);
}
/* mov dword or qword [mem], imm32 (sign extended) */
static void e_stim(Jit *j, int w, int base, int index, int32_t disp, int32_t v)
{
    e_rmx(j, 0, w, 0xc7, 0, base, index, disp);
    e4(j, v);
}
/* 8 bits in memory */
static void e_stim8(Jit *j, int base, int32_t disp, int v)
{
    e_rm(j, 0, 0, 0xc6, 0, base, disp);
    e1(j, v);
}
/* compares 16 bits in memory, and the bits v of 32 bits in memory with zero */
static void e_cmp16(Jit *j, int base, int32_t disp, int v)
{
    e_rm(j, 0x66, 0, 0x81, 7, base, disp);
    e1(j, v & 0xff);
    e1(j, v >> 8);
}
static void e_testm(Jit *j, int base, int32_t disp, uint32_t v)
{
    e_rm(j, 0, 0, 0xf7, 0, base, disp);
    e4(j, v);
}
/* plus and minus one for 32 bits in memory, with the flags */
#define e_incm(j, base, disp) e_rm(j, 0, 0, 0xff, 0, base, disp)
#define e_decm(j, base, disp) e_rm(j, 0, 0, 0xff, 1, base, disp)

#define X_SHL 4
#define X_SHR 5
#define X_SAR 7
static void e_shift(Jit *j, int num, int r, int n)
{
    e_rr(j, 0, 0, 0xc1, num, r);
    e1(j, n);
}
#define e_shl4(j, r) (e_rr(j, 0, 1, 0xc1, 4, r), e1(j, 4))
/* by the number in JR_Y, modulo 32 */
#define e_shiftcl(j, num, r) e_rr(j, 0, 0, 0xd3, num, r)
/* the uint32 k << shift, for an address */
static void e_index(Jit *j, int r, int k, int shift)
{
    e_mov(j, 0, r, k);
    if (shift) {
        e_rr(j, 0, 1, 0xc1, 4, r);
        e1(j, shift);
    }
}
/* r *= s, and r = s * v */
#define e_mul(j, r, s) e_rr(j, 0, 0, 0x1af, r, s)
static void e_muli(Jit *j, int r, int s, int32_t v)
{
    e_rr(j, 0, 0, 0x69, r, s);
    e4(j, v);
}
/* JR_TAG = a % b, both not negative. Changes JR_X. */
static void e_mod(Jit *j, int a, int b)
{
    e_mov(j, 0, RAX, a);
    e_movi(j, RDX, 0);
    e_rr(j, 0, 0, 0xf7, 6, b);
}
#define e_not(j, r) e_rr(j, 0, 0, 0xf7, 2, r)
/* with CC_O and CC_S */
#define e_neg(j, r) e_rr(j, 0, 0, 0xf7, 3, r)
/* d = s if cc */
#define e_cmov(j, cc, d, s) e_rr(j, 0, 0, 0x140 | (cc), d, s)

#define e_movsd_load(j, x, base, index, disp) e_rmx(j, 0xf2, 0, 0x110, x, base, index, disp)
#define e_movsd_store(j, x, base, index, disp) e_rmx(j, 0xf2, 0, 0x111, x, base, index, disp)
#define e_movaps(j, d, s) e_rr(j, 0, 0, 0x128, d, s)
#define e_movups_load(j, x, base, index, disp) e_rmx(j, 0, 0, 0x110, x, base, index, disp)
#define e_movups_store(j, x, base, index, disp) e_rmx(j, 0, 0, 0x111, x, base, index, disp)
/* a slot to another one, from F on. Read as its two words: a load of both at once waits for a long time when
   they have just been written one by one. */
static void e_copy16(Jit *j, int32_t from, int32_t to)
{
    e_movsd_load(j, 0, JR_F, -1, from);
    e_rmx(j, 0, 0, 0x116, 0, JR_F, -1, from + 8); /* movhps */
    e_movups_store(j, 0, JR_F, -1, to);
}
#define e_sd(j, op, d, s) e_rr(j, 0xf2, 0, op, d, s)
#define XS_ADD 0x158
#define XS_MUL 0x159
#define XS_SUB 0x15c
#define XS_DIV 0x15e
#define XS_SQRT 0x151
#define e_ucomi(j, a, b) e_rr(j, 0x66, 0, 0x12e, a, b)
#define e_cvt_i2d(j, w, x, r) (e_rr(j, 0, 0, 0x157, x, x), e_rr(j, 0xf2, w, 0x12a, x, r))
#define e_movq_xr(j, x, r) e_rr(j, 0x66, 1, 0x16e, x, r)
#define e_movq_rx(j, r, x) e_rr(j, 0x66, 1, 0x17e, x, r)
/* an int32 in memory as a double */
static void e_cvt_m2d(Jit *j, int x, int base, int32_t disp)
{
    e_rr(j, 0, 0, 0x157, x, x);
    e_rm(j, 0xf2, 0, 0x12a, x, base, disp);
}
/* a double as an int32: any number when it has no such value */
#define e_cvt_d2i(j, r, x) e_rr(j, 0xf2, 0, 0x12c, r, x)
/* the low half of the int64 of a double is in r after this. CC_O: it can be out of the range. Changes
   JR_X. */
static void e_cvt_d2i64(Jit *j, int r, int x)
{
    e_rr(j, 0xf2, 1, 0x12c, r, x);
    /* out of the range: 0x8000000000000000 */
    e_mov(j, 1, RAX, r);
    e_rr(j, 0, 1, 0xf7, 3, RAX);
}
/* d = -s, and d = |s|. They change JR_X. */
static void e_fneg(Jit *j, int d, int s)
{
    e_movi(j, RAX, 1ull << 63);
    e_movq_xr(j, d, RAX);
    e_rr(j, 0, 0, 0x157, d, s);
}
static void e_fabs(Jit *j, int d, int s)
{
    e_movq_rx(j, RAX, s);
    e_rr(j, 0, 1, 0x1ba, 6, RAX); /* btr */
    e1(j, 63);
    e_movq_xr(j, d, RAX);
}
/* d = floor(s) or ceil(s) */
static void e_round(Jit *j, int d, int s, BOOL up)
{
    e1(j, 0x66);
    if ((d | s) & 8)
        e1(j, 0x40 | (d & 8) >> 1 | (s & 8) >> 3);
    e1(j, 0x0f);
    e1(j, 0x3a);
    e1(j, 0x0b);
    e1(j, 0xc0 | (d & 7) << 3 | (s & 7));
    e1(j, up ? 10 : 9);
}
/* CC_E when the double x, which has the value of the int32 g, is -0. Changes JR_X. */
static void e_test_neg0(Jit *j, int x, int g)
{
    e_movq_rx(j, RAX, x);
    e_rr(j, 0, 1, 0xc1, 7, RAX); /* sar */
    e1(j, 63);
    e_not(j, RAX);
    e_rr(j, 0, 0, X_OR, RAX, g);
}
/* compares x with 0. Returns the condition for a number that is true in JavaScript. */
static int e_ftruth(Jit *j, int x)
{
    e_rr(j, 0, 0, 0x157, 0, 0);
    e_ucomi(j, x, 0);
    return CC_NE;
}

/* JR_X gets the truth of cc, or of a == b after e_ucomi, with neg the opposite of that. Only its low
   byte is right until e_set_to. Changes JR_Y. */
static void e_set(Jit *j, int cc)
{
    e_op(j, 0, 0, 0x190 | cc, 0, 0, 0);
    e1(j, 0xc0);
}
static void e_set_feq(Jit *j, int neg)
{
    e_op(j, 0, 0, 0x19b, 0, 0, 0); /* setnp al */
    e1(j, 0xc0);
    e_op(j, 0, 0, 0x194, 0, 0, 0); /* sete cl */
    e1(j, 0xc1);
    e_rr(j, 0, 0, X_AND, RAX, RCX);
    if (neg)
        e_alui(j, 0, X_XOR, RAX, 1);
}
#define e_set_to(j, r) e_rr(j, 0, 0, 0x1b6, r, RAX)

/* an element of a typed array, as an int32 or a double */
enum { E_U8, E_S8, E_U16, E_S16, E_S32, E_F32, E_F64 };
static void e_load_num(Jit *j, int kind, int r, int base, int index)
{
    static const struct { uint8_t pfx; uint16_t op; } ops[] = {
        { 0, 0x1b6 }, { 0, 0x1be }, { 0, 0x1b7 }, { 0, 0x1bf }, { 0, 0x8b }, { 0xf3, 0x15a },
        { 0xf2, 0x110 },
    };
    e_rmx(j, ops[kind].pfx, 0, ops[kind].op, r, base, index, 0);
}
/* the same as a store of the int32 or the double r: the low bits of an int. Changes the double
   register 0. */
static void e_store_num(Jit *j, int kind, int r, int base, int index)
{
    switch (kind) {
    case E_U8: case E_S8:
        /* these registers need a REX prefix for their low byte */
        if (r >= RSP && r <= RDI && !((base | index) & 8))
            e1(j, 0x40);
        e_rmx(j, 0, 0, 0x88, r, base, index, 0);
        break;
    case E_U16: case E_S16:
        e_rmx(j, 0x66, 0, 0x89, r, base, index, 0);
        break;
    case E_S32:
        e_storex(j, 0, r, base, index, 0);
        break;
    case E_F32:
        e_sd(j, 0x15a, 0, r); /* cvtsd2ss */
        e_rmx(j, 0xf3, 0, 0x111, 0, base, index, 0);
        break;
    default:
        e_movsd_store(j, r, base, index, 0);
    }
}

/* an address near the runtime, as all of the heap is, when the heap is not too big */
static BOOL e_near(Jit *j, const void *p, int32_t *disp)
{
    intptr_t d = (intptr_t)p - (intptr_t)j->rt;
    *disp = d;
    return d == (int32_t)d;
}
static void e_ptr(Jit *j, int r, const void *p)
{
    int32_t d;
    if (e_near(j, p, &d))
        e_lea(j, 1, r, JR_RT, d);
    else
        e_movp(j, r, p);
}
/* the base and the offset of an address for an instruction. It can need JR_X. */
static int e_at(Jit *j, const void *p, int32_t *disp)
{
    if (e_near(j, p, disp))
        return JR_RT;
    e_movp(j, RAX, p);
    *disp = 0;
    return RAX;
}

static void e_call(Jit *j, const void *fn)
{
    e_movp(j, RAX, fn);
    e1(j, 0xff);
    e1(j, 0xd0);
}

/* stops the program: JIT_FACT_CHECK */
#define e_trap(j) e1(j, 0xcc)
/* a short jump forward inside a sequence: where to patch it */
static uint8_t *e_jcc8(Jit *j, int cc) { e1(j, 0x70 | cc); e1(j, 0); return j->p; }
static uint8_t *e_jmp8(Jit *j) { e1(j, 0xeb); e1(j, 0); return j->p; }
static void e_here8(Jit *j, uint8_t *at)
{
    if (j->p - at > 127)
        JIT_BUG(j);
    at[-1] = j->p - at;
}
/* a jump whose place is set later: where, for e_patch */
static uint32_t e_jcc(Jit *j, int cc)
{
    e1(j, 0x0f);
    e1(j, 0x80 | cc);
    e4(j, 0);
    return j->p - 4 - j->buf;
}
static uint32_t e_jmp(Jit *j)
{
    e1(j, 0xe9);
    e4(j, 0);
    return j->p - 4 - j->buf;
}
static void e_jmp_to(Jit *j, uint32_t to)
{
    e1(j, 0xe9);
    e4(j, to - (uint32_t)(j->p + 4 - j->buf));
}
static void e_patch(Jit *j, uint32_t site, uint32_t to)
{
    uint32_t v = to - (site + 4);
    memcpy(JIT_AT(j, site), &v, 4);
}

/* A call in machine code. The callee finds two words on the machine stack: where it returns to, and
   above it the number of the JSite.
   - e_site gives the number. Only e_alui, e_mov and e_load can come between it and the call.
   - e_call_y calls the address in JR_Y. The code there can also be reached by a jump.
   - e_call_over calls what starts at the next e_called, with its result.
   - e_site_gone is where the callee returns to. It changes JR_Y.
   - e_ret returns. */
static void e_site(Jit *j, int64_t n)
{
    e1(j, 0x68); /* push */
    e4(j, n);
}
static void e_site_gone(Jit *j) { e1(j, 0x59); /* pop rcx */ }
/* an entry as of a call from the site n, which nothing returns to */
static void e_virt(Jit *j, int64_t n)
{
    e_site(j, n);
    e1(j, 0x6a); /* push 0 */
    e1(j, 0);
}
static void e_call_y(Jit *j)
{
    e1(j, 0xff); /* call rcx */
    e1(j, 0xd1);
}
static uint32_t e_call_over(Jit *j)
{
    e1(j, 0xe8);
    e4(j, 0);
    return j->p - 4 - j->buf;
}
static void e_called(Jit *j, uint32_t at) { e_patch(j, at, j->p - j->buf); }
/* The call at `at` goes to the address to at once, where its e_called only jumps to. */
static void e_call_to(Jit *j, uint32_t at, uint32_t to) { e_patch(j, at, to); }
static void e_ret(Jit *j) { e1(j, 0xc3); }

/* A call of what all pieces share at the address to, which starts with e_sub_in and ends with
   e_sub_out. There the stack is JIT_SUB_ODD bytes from a multiple of 16. */
#define JIT_SUB_ODD 8
static void e_sub(Jit *j, uint32_t to)
{
    e1(j, 0xe8);
    e4(j, to - (uint32_t)(j->p + 4 - j->buf));
}
#define e_sub_in(j) ((void)0)
#define e_sub_out(j) e1(j, 0xc3)

/* What was written from the address from on will run. */
#define e_flush(j, from, size) ((void)0)
#define jit_system() ((void)0)
#define jit_unlock() ((void)0)
#define jit_lock() ((void)0)

#ifndef JIT_ASM_ONLY /* lre-jit-x64.h needs no more */
static void jit_left(Jit *j, JSValue *F, int64_t *sp);
static void jit_headers(Jit *j, JSValue *F, int64_t *sp);
static uint64_t jit_stub(Jit *j, uint32_t id, JSValue *F, uint64_t *save);

/* calls a helper that can run anything, which needs the headers of the frames and the call depth */
static void e_help(Jit *j, const void *fn)
{
    e_movp(j, R11, fn);
    e1(j, 0xe8);
    e4(j, jit_help_at(j, fn) - (uint32_t)(j->p + 4 - j->buf));
}

/* JSRuntime.call_depth, from the machine stack in a thunk */
static void e_depth(Jit *j)
{
    e_movp(j, RAX, &j->top);
    e_load(j, 1, RAX, RAX, 0);
    e_rr(j, 0, 1, X_SUB, RAX, RSP);
    e_rr(j, 0, 1, 0xc1, 5, RAX); /* shr */
    e1(j, 4);
    e_store(j, 0, RAX, JR_RT, offsetof(JSRuntime, call_depth));
}
#define JIT_LATE_SP(sp) ((sp) + 1) /* above the return address of the thunk */

/* The code that all pieces use: the way in, the ways out (Jit.t_exit), and what calls helpers and
   the compiler. */
static void jit_thunks(Jit *j)
{
    static const uint8_t saved[] = { RBX, RBP, R12, R13, R14, R15 };
    uint8_t *at;
    int i, r;
    uint32_t ret, out;
    j->enter = (void *)j->p;
    for (i = 0; i < 6; i++) {
        if (saved[i] & 8)
            e1(j, 0x41);
        e1(j, 0x50 | (saved[i] & 7));
    }
    e_alui(j, 1, X_SUB, RSP, 8);
    e_mov(j, 1, JR_RT, RDI);
    e_mov(j, 1, JR_SF, RSI);
    e_mov(j, 1, JR_F, RDX);
    e_movp(j, RAX, &j->rsp);
    e_store(j, 1, RSP, RAX, 0);
    /* 16 bytes of it are a frame: call_depth is not counted while this runs */
    e_load(j, 0, RAX, JR_RT, offsetof(JSRuntime, call_depth));
    e_shl4(j, RAX);
    e_rmx(j, 0, 1, 0x8d, RAX, RSP, RAX, -24);
    e_movp(j, RDX, &j->top);
    e_store(j, 1, RAX, RDX, 0);
    e_load(j, 0, RDX, JR_RT, offsetof(JSRuntime, max_call_depth));
    e_shl4(j, RDX);
    e_rr(j, 0, 1, X_SUB, RAX, RDX);
    e_alui(j, 1, X_ADD, RAX, 8);
    e_store(j, 1, RAX, JR_RT, offsetof(JSRuntime, jit_sp));
    /* the return of the first frame, as if a call had been here */
    e1(j, 0x6a); /* push -1 */
    e1(j, 0xff);
    e1(j, 0xe8); /* call over the jump after it */
    e4(j, 5);
    e1(j, 0xe9);
    ret = j->p - j->buf;
    e4(j, 0);
    at = j->p;
    e1(j, 0xff); /* jmp rcx */
    e1(j, 0xe1);
    for (r = 0; r < 5; r++) {
        j->t_exit[r] = j->p - j->buf;
        e_movp(j, RCX, j);
        e_store(j, 1, JR_F, RCX, offsetof(Jit, F));
        e_stim(j, 0, RCX, -1, offsetof(Jit, why), r);
        if (r != JIT_RETURN) {
            e_store(j, 1, RAX, RCX, offsetof(Jit, at));
            e_mov(j, 1, RDI, RCX);
            e_mov(j, 1, RSI, JR_F);
            e_mov(j, 1, RDX, RSP);
            e_call(j, jit_left);
            e_movp(j, RCX, j);
            e_load(j, 1, RAX, RCX, offsetof(Jit, at));
        }
        e_load(j, 1, RSP, RCX, offsetof(Jit, rsp));
        if (r != JIT_RETURN) {
            /* back to the place after the call above with a return, or else the processor would
               predict all the returns of C after this wrong */
            e1(j, 0x6a); /* push -2 */
            e1(j, 0xfe);
            e_movp(j, RCX, at - 5);
            e1(j, 0x51); /* push rcx */
            e1(j, 0xc3);
            continue;
        }
        out = j->p - j->buf;
        e_alui(j, 1, X_ADD, RSP, 8);
        for (i = 5; i >= 0; i--) {
            if (saved[i] & 8)
                e1(j, 0x41);
            e1(j, 0x58 | (saved[i] & 7));
        }
        e1(j, 0xc3);
    }
    /* the first frame has returned, or this leaves */
    j->t_return = j->p - j->buf;
    e_patch(j, ret, j->t_return);
    e1(j, 0x59); /* pop rcx */
    e_alui(j, 0, X_CMP, RCX, -1);
    e_patch(j, e_jcc(j, CC_NE), out);
    e_movp(j, RCX, &j->ret);
    e_store(j, 1, RAX, RCX, 0);
    e_store(j, 1, RDX, RCX, 8);
    e_jmp_to(j, j->t_exit[JIT_RETURN]);
    j->t_frame = j->p - j->buf;
    e_load(j, 1, RAX, JR_F, offsetof(RVHeader, rf));
    e_alui(j, 1, X_ADD, RAX, offsetof(RVFunc, code));
    e_jmp_to(j, j->t_exit[JIT_FRAME]);
    j->t_late = j->p - j->buf;
    e_depth(j);
    e_movp(j, RAX, &j->late);
    e_store(j, 1, JR_F, RAX, 0);
    e_store(j, 1, RSP, RAX, 8);
    e1(j, 0x41); /* jmp r11 */
    e1(j, 0xff);
    e1(j, 0xe3);
    j->t_help = j->p - j->buf;
    {
        static const uint8_t args[] = { RDI, RSI, RDX, RCX, R8, R11 };
        uint8_t *at;
        e_depth(j);
        e_alumi(j, 1, X_CMP, RSP, -1, 16, 0);
        at = e_jcc8(j, CC_S);
        for (i = 0; i < 6; i++) {
            if (args[i] & 8)
                e1(j, 0x41);
            e1(j, 0x50 | (args[i] & 7));
        }
        e_movp(j, RDI, j);
        e_mov(j, 1, RSI, JR_F);
        e_lea(j, 1, RDX, RSP, 48 + 8);
        e_alui(j, 1, X_SUB, RSP, 8);
        e_call(j, jit_headers);
        e_alui(j, 1, X_ADD, RSP, 8);
        for (i = 5; i >= 0; i--) {
            if (args[i] & 8)
                e1(j, 0x41);
            e1(j, 0x58 | (args[i] & 7));
        }
        e_here8(j, at);
        e1(j, 0x41); /* jmp r11 */
        e1(j, 0xff);
        e1(j, 0xe3);
        for (r = 0; r < countof(j->t_quick); r++) {
            j->t_quick[r] = j->p - j->buf;
            for (i = 0; i < 6; i++) {
                if (args[i] & 8)
                    e1(j, 0x41);
                e1(j, 0x50 | (args[i] & 7));
            }
            e_alui(j, 1, X_SUB, RSP, 8);
            e_call(j, jit_quick[r]);
            e_alui(j, 1, X_ADD, RSP, 8);
            e_alu(j, 0, X_TEST, RAX, RAX);
            at = e_jcc8(j, CC_NE);
            for (i = 5; i >= 0; i--) {
                if (args[i] & 8)
                    e1(j, 0x41);
                e1(j, 0x58 | (args[i] & 7));
            }
            e_jmp_to(j, j->t_help);
            e_here8(j, at);
            e_alui(j, 1, X_ADD, RSP, 48);
            e_alu(j, 0, X_XOR, RAX, RAX);
            e1(j, 0xc3);
        }
    }
    j->t_stub = j->p - j->buf;
    e_alui(j, 1, X_SUB, RSP, 256);
    for (r = 0; r < 16; r++) {
        if (((JR_GPRS | 1u << RAX) >> r) & 1)
            e_store(j, 1, r, RSP, r * 8);
        if (JR_XMMS >> r & 1)
            e_movsd_store(j, r, RSP, -1, 128 + r * 8);
    }
    e_movp(j, RDI, j);
    e_mov(j, 0, RSI, RCX);
    e_mov(j, 1, RDX, JR_F);
    e_mov(j, 1, RCX, RSP);
    e_call(j, jit_stub);
    e_mov(j, 1, RCX, RAX);
    for (r = 0; r < 16; r++) {
        if (((JR_GPRS | 1u << RAX) >> r) & 1)
            e_load(j, 1, r, RSP, r * 8);
        if (JR_XMMS >> r & 1)
            e_movsd_load(j, r, RSP, -1, 128 + r * 8);
    }
    e_alui(j, 1, X_ADD, RSP, 256);
    e1(j, 0xff);
    e1(j, 0xe1);
}
#endif

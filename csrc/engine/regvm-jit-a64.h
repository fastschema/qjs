/* qjs: the assembler of the JIT for arm64. It has the functions of regvm-jit-x64.h, which says what
   they do. */

/* The numbers of registers for the compiler, which are below 16. Values are first in the ones that C
   functions keep. */
enum { R_X, R_Y, R_S0, R_S1, R_S2, R_S3, R_S4, R_S5, R_A2, R_A1, R_A0, R_A4, R_F, R_RT, R_SF, R_SP };
#define JR_F R_F
#define JR_RT R_RT
#define JR_SF R_SF
#define JR_SP R_SP
#define JR_X R_X
#define JR_Y R_Y
#define JR_TAG R_A2
#define JR_A0 R_A0
#define JR_A1 R_A1
#define JR_A2 R_A2
#define JR_A3 R_Y
#define JR_A4 R_A4
#define JR_SAVED (1u << R_S0 | 1u << R_S1 | 1u << R_S2 | 1u << R_S3 | 1u << R_S4 | 1u << R_S5)
#define JR_GPRS (JR_SAVED | 1u << R_A0 | 1u << R_A1 | 1u << R_A2 | 1u << R_A4)
#define JR_XMMS 0xfffcu
/* A jump goes 128 MiB, also from a block before the first one to a block after it. */
#define JR_REACH (60 << 20)

/* The registers of the processor. x18 belongs to the operating system and x28 to Go. The ones below
   are only used here: AR_V for a value, AR_A for an address, AR_T for what both of them need,
   AR_SITE for the number of a JSite, AR_FN for a helper, and 31 is sp or zero. The double register
   31 is for this file too. */
static const uint8_t jr_g[16] = { 9, 3, 20, 23, 24, 25, 26, 27, 2, 1, 0, 4, 19, 21, 22, 31 };
static const uint8_t jr_x[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 16, 17, 18, 19, 20, 21, 22, 23 };
enum { AR_FN = 11, AR_T = 14, AR_A = 15, AR_V = 16, AR_SITE = 17, AR_LR = 30, AR_0 = 31, AR_SP = 31 };
#define a_g(r) jr_g[r]
#define a_d(x) jr_x[x]

/* the conditions of the processor */
enum { CC_E, CC_NE, CC_AE, CC_B, CC_S, CC_NS, CC_O, CC_NO, CC_A, CC_BE, CC_GE, CC_L, CC_G, CC_LE,
       CC_P = CC_O, CC_NP = CC_NO, CC_FGT = CC_G, CC_FGE = CC_GE, CC_MUL_O = CC_NE };

/* ---- instructions, with the registers of the processor ---- */

static force_inline void e4(Jit *j, uint32_t v) { memcpy(j->p, &v, 4); j->p += 4; }
/* stops the program: JIT_FACT_CHECK */
#define e_trap(j) e4(j, 0xd4200000)

/* d = op(n, m). op is the instruction without registers, and w is for 64 bits. */
static void a_rrr(Jit *j, int w, uint32_t op, int d, int n, int m)
{
    e4(j, op | (uint32_t)(w != 0) << 31 | m << 16 | n << 5 | d);
}
#define A_ADD 0x0b000000
#define A_ADDS 0x2b000000
#define A_SUB 0x4b000000
#define A_SUBS 0x6b000000
#define A_AND 0x0a000000
#define A_ANDS 0x6a000000
#define A_OR 0x2a000000
#define A_ORN 0x2a200000
#define A_XOR 0x4a000000
/* the forms of ADD, SUB and CMP in which n is sp and not zero */
#define A_EXT 0x00206000

/* adrp and the offset in the page, if p is less than 4 GiB away */
static BOOL a_page(Jit *j, int d, uintptr_t p, int32_t *lo)
{
    int64_t n = (int64_t)(p >> 12) - (int64_t)((uintptr_t)j->p >> 12);
    if (n < -(1 << 20) || n >= 1 << 20)
        return FALSE;
    e4(j, 0x90000000 | (uint32_t)(n & 3) << 29 | (uint32_t)(n >> 2 & 0x7ffff) << 5 | d);
    *lo = p & 4095;
    return TRUE;
}

static void a_movi(Jit *j, int d, uint64_t v)
{
    int i, zeros = 0, ones = 0, first = 1;
    int32_t lo;
    uint64_t skip;
    for (i = 0; i < 64; i += 16) {
        zeros += (v >> i & 0xffff) == 0;
        ones += (v >> i & 0xffff) == 0xffff;
    }
    if (zeros < 2 && ones < 2 && a_page(j, d, v, &lo)) {
        if (lo)
            e4(j, 0x91000000 | lo << 10 | d << 5 | d); /* add */
        return;
    }
    skip = ones > zeros ? 0xffff : 0;
    for (i = 0; i < 64; i += 16) {
        uint32_t part = v >> i & 0xffff;
        if (part == skip)
            continue;
        if (!first)
            e4(j, 0xf2800000 | (uint32_t)i << 17 | part << 5 | d); /* movk */
        else if (skip)
            e4(j, 0x92800000 | (uint32_t)i << 17 | (part ^ 0xffff) << 5 | d); /* movn */
        else
            e4(j, 0xd2800000 | (uint32_t)i << 17 | part << 5 | d); /* movz */
        first = 0;
    }
    if (first)
        e4(j, (skip ? 0x92800000 : 0xd2800000) | d);
}

/* d = n + v, or with the flags. d is sp or zero as the instruction has it: sp without the flags. */
static void a_addi(Jit *j, int w, int flags, int d, int n, int64_t v)
{
    uint32_t op = (w ? 0x91000000u : 0x11000000u) | (flags ? 0x20000000u : 0);
    uint64_t a = v < 0 ? -(uint64_t)v : (uint64_t)v;
    if (v < 0)
        op |= 0x40000000;
    if (a < 4096) {
        e4(j, op | (uint32_t)a << 10 | n << 5 | d);
    } else if (a < 4096 << 12 && !(a & 4095)) {
        e4(j, op | 1 << 22 | (uint32_t)(a >> 12) << 10 | n << 5 | d);
    } else if (a < 4096 << 12 && !flags) {
        e4(j, op | 1 << 22 | (uint32_t)(a >> 12) << 10 | n << 5 | d);
        e4(j, op | (uint32_t)(a & 4095) << 10 | d << 5 | d);
    } else {
        a_movi(j, AR_T, w ? (uint64_t)v : (uint32_t)v);
        a_rrr(j, w, (flags ? A_ADDS : A_ADD) | (w ? A_EXT : 0), d, n, AR_T);
    }
}
/* compares n with v */
static void a_cmpi(Jit *j, int w, int n, int32_t v)
{
    if (v == INT32_MIN) {
        a_movi(j, AR_T, w ? (uint64_t)(int64_t)v : (uint32_t)v);
        a_rrr(j, w, A_SUBS, AR_0, n, AR_T);
    } else {
        a_addi(j, w, 1, AR_0, n, v ? -(int64_t)v : 0);
        if (!v)
            j->p[-1] |= 0x40; /* cmp, which has the carry of a subtraction */
    }
}

/* the code of v as the operand of AND, OR and XOR, or 0 when it has none */
static uint32_t a_mask(int w, uint64_t v)
{
    int size = 64, r, ones;
    uint64_t all, x;
    if (!w)
        v = (uint32_t)v | v << 32;
    if (v == 0 || ~v == 0)
        return 0;
    while (size > 2 && !((v ^ v >> size / 2) & (((uint64_t)1 << size / 2) - 1)))
        size /= 2;
    all = ~(uint64_t)0 >> (64 - size);
    v &= all;
    for (r = 0; r < size; r++) {
        x = r ? (v >> r | v << (size - r)) & all : v;
        if (!(x & (x + 1)))
            break;
    }
    if (r == size)
        return 0;
    ones = __builtin_popcountll(x);
    return (uint32_t)(size == 64) << 22 | (uint32_t)((size - r) % size) << 16 |
           (uint32_t)((~(size * 2 - 1) & 63) | (ones - 1)) << 10;
}
/* d = op(n, v) for AND, ANDS, OR and XOR */
static void a_logi(Jit *j, int w, uint32_t op, int d, int n, uint64_t v)
{
    uint32_t m = a_mask(w, v);
    if (m) {
        e4(j, op + 0x08000000 | 0x10000000 | (uint32_t)(w != 0) << 31 | m | n << 5 | d);
    } else {
        a_movi(j, AR_T, w ? v : (uint32_t)v);
        a_rrr(j, w, op, d, n, AR_T);
    }
}

/* loads and stores: the bits of the instruction that say what, and the size as a power of 2 */
#define M_LOAD 0x00400000
#define M_STORE 0
#define M_SX 0x00c00000 /* a load with the sign, to 32 bits */
#define M_D 0x04000000
#define M_Q_LOAD 0x04c00000
#define M_Q_STORE 0x04800000
/* the register with the address base + index + disp is returned, and what is left of disp */
static int a_addr(Jit *j, int base, int index, int32_t *disp, int size)
{
    int b = a_g(base);
    if (index >= 0) {
        a_rrr(j, 1, A_ADD | (b == AR_SP ? A_EXT : 0), AR_A, b, a_g(index));
        b = AR_A;
    }
    if (*disp < -256 || *disp >= 4096 << size || (*disp > 255 && (*disp & ((1 << size) - 1)))) {
        a_addi(j, 1, 0, AR_A, b, *disp);
        *disp = 0;
        b = AR_A;
    }
    return b;
}
/* disp is one that a_addr has left */
static void a_mem(Jit *j, uint32_t op, int size, int r, int b, int32_t disp)
{
    op |= 0x38000000 | (size < 4 ? (uint32_t)size << 30 : 0) | b << 5 | r;
    if (disp >= 0 && !(disp & ((1 << size) - 1)))
        e4(j, op | 1 << 24 | (uint32_t)(disp >> size) << 10);
    else
        e4(j, op | (uint32_t)(disp & 511) << 12);
}
static void a_memx(Jit *j, uint32_t op, int size, int r, int base, int index, int32_t disp)
{
    if (index >= 0 && disp == 0) {
        e4(j, op | 0x38206800 | (size < 4 ? (uint32_t)size << 30 : 0) | a_g(index) << 16 |
              a_g(base) << 5 | r);
    } else {
        int b = a_addr(j, base, index, &disp, size);
        a_mem(j, op, size, r, b, disp);
    }
}

/* ---- the functions of the compiler ---- */

#define e_loadx(j, w, r, base, index, disp) a_memx(j, M_LOAD, 2 + (w), a_g(r), base, index, disp)
#define e_load(j, w, r, base, disp) e_loadx(j, w, r, base, -1, disp)
#define e_storex(j, w, r, base, index, disp) a_memx(j, M_STORE, 2 + (w), a_g(r), base, index, disp)
#define e_prefetch(j, base, disp) a_memx(j, 0x00800000, 3, 0, base, -1, disp)
#define e_store(j, w, r, base, disp) e_storex(j, w, r, base, -1, disp)
#define e_lea(j, w, r, base, disp) a_addi(j, w, 0, a_g(r), a_g(base), disp)

enum { X_ADD, X_OR, X_AND, X_SUB, X_XOR, X_CMP, X_TEST };

#define e_movi(j, r, v) a_movi(j, a_g(r), v)
#define e_mov32(j, r, v) a_movi(j, a_g(r), (uint32_t)(v))
#define e_movp(j, r, p) a_movi(j, a_g(r), (uintptr_t)(p))
static void e_mov(Jit *j, int w, int d, int s)
{
    /* one of 32 bits clears the others also when d is s */
    if (d != s || !w)
        a_rrr(j, w, A_OR, a_g(d), AR_0, a_g(s));
}

static void e_alu(Jit *j, int w, int op, int r, int s)
{
    static const uint32_t ops[] = { A_ADDS, A_OR, A_ANDS, A_SUBS, A_XOR, A_SUBS, A_ANDS };
    a_rrr(j, w, ops[op], op >= X_CMP ? AR_0 : a_g(r), a_g(r), a_g(s));
}
static void e_or_test(Jit *j, int r, int s)
{
    a_rrr(j, 0, A_OR, a_g(r), a_g(r), a_g(s));
    a_rrr(j, 0, A_ANDS, AR_0, a_g(r), a_g(r));
}
static void e_cmpm(Jit *j, int w, int r, int base, int32_t disp)
{
    a_memx(j, M_LOAD, 2 + w, AR_V, base, -1, disp);
    a_rrr(j, w, A_SUBS | (r == R_SP ? A_EXT : 0), AR_0, a_g(r), AR_V);
}

static void e_alui(Jit *j, int w, int op, int r, int32_t v)
{
    int g = a_g(r);
    switch (op) {
    case X_ADD: a_addi(j, w, g != AR_SP, g, g, v); break;
    case X_SUB:
        if (v == INT32_MIN) {
            a_movi(j, AR_T, w ? (uint64_t)(int64_t)v : (uint32_t)v);
            a_rrr(j, w, A_SUBS, g, g, AR_T);
        } else {
            a_addi(j, w, g != AR_SP, g, g, -(int64_t)v);
        }
        break;
    case X_CMP: a_cmpi(j, w, g, v); break;
    case X_AND: a_logi(j, w, A_ANDS, g, g, (int64_t)v); break;
    case X_OR: a_logi(j, w, A_OR, g, g, (int64_t)v); break;
    case X_XOR: a_logi(j, w, A_XOR, g, g, (int64_t)v); break;
    default: JIT_BUG(j);
    }
}
#define e_cmp_id(j, r, id) a_cmpi(j, 0, a_g(r), (int32_t)(id))
static void e_alumi(Jit *j, int w, int op, int base, int index, int32_t disp, int32_t v)
{
    int b = a_addr(j, base, index, &disp, 2 + w);
    a_mem(j, M_LOAD, 2 + w, AR_V, b, disp);
    if (op == X_CMP) {
        a_cmpi(j, w, AR_V, v);
    } else if (op == X_ADD || op == X_SUB) {
        a_addi(j, w, 1, AR_V, AR_V, op == X_ADD ? v : -(int64_t)v);
        a_mem(j, M_STORE, 2 + w, AR_V, b, disp);
    } else if (op == X_AND || op == X_OR || op == X_XOR) {
        a_logi(j, w, op == X_AND ? A_ANDS : op == X_OR ? A_OR : A_XOR, AR_V, AR_V, (int64_t)v);
        a_mem(j, M_STORE, 2 + w, AR_V, b, disp);
    } else {
        JIT_BUG(j);
    }
}
static void e_stim(Jit *j, int w, int base, int index, int32_t disp, int32_t v)
{
    int b = a_addr(j, base, index, &disp, 2 + w);
    if (v)
        a_movi(j, AR_V, w ? (uint64_t)(int64_t)v : (uint32_t)v);
    a_mem(j, M_STORE, 2 + w, v ? AR_V : AR_0, b, disp);
}
static void e_stim8(Jit *j, int base, int32_t disp, int v)
{
    int b = a_addr(j, base, -1, &disp, 0);
    a_movi(j, AR_V, v & 0xff);
    a_mem(j, M_STORE, 0, AR_V, b, disp);
}
static void e_cmp16(Jit *j, int base, int32_t disp, int v)
{
    a_memx(j, M_LOAD, 1, AR_V, base, -1, disp);
    a_cmpi(j, 0, AR_V, v);
}
static void e_testm(Jit *j, int base, int32_t disp, uint32_t v)
{
    a_memx(j, M_LOAD, 2, AR_V, base, -1, disp);
    a_logi(j, 0, A_ANDS, AR_0, AR_V, v);
}
static void a_addm(Jit *j, int base, int32_t disp, int v)
{
    int b = a_addr(j, base, -1, &disp, 2);
    a_mem(j, M_LOAD, 2, AR_V, b, disp);
    a_addi(j, 0, 1, AR_V, AR_V, v);
    a_mem(j, M_STORE, 2, AR_V, b, disp);
}
#define e_incm(j, base, disp) a_addm(j, base, disp, 1)
#define e_decm(j, base, disp) a_addm(j, base, disp, -1)

/* the bits from imms down go up by 32 or 64 - immr: all shifts by a constant */
static void a_bits(Jit *j, uint32_t op, int d, int n, int immr, int imms)
{
    e4(j, op | immr << 16 | imms << 10 | n << 5 | d);
}
#define A_UBFM32 0x53000000
#define A_UBFM64 0xd3400000
#define A_SBFM32 0x13000000
enum { X_SHL, X_SHR, X_SAR };
static void e_shift(Jit *j, int num, int r, int n)
{
    if (num == X_SHL)
        a_bits(j, A_UBFM32, a_g(r), a_g(r), (32 - n) & 31, 31 - n);
    else
        a_bits(j, num == X_SHR ? A_UBFM32 : A_SBFM32, a_g(r), a_g(r), n, 31);
}
#define e_shl4(j, r) a_bits(j, A_UBFM64, a_g(r), a_g(r), 60, 59)
#define e_shiftcl(j, num, r) a_rrr(j, 0, 0x1ac02000 | (num) << 10, a_g(r), a_g(r), a_g(R_Y))
#define e_index(j, r, k, shift) a_bits(j, A_UBFM64, a_g(r), a_g(k), (64 - (shift)) & 63, 31)

/* a product of 64 bits is the one of 32 bits if it has no others: CC_MUL_O */
static void a_mul(Jit *j, int d, int n, int m)
{
    a_rrr(j, 1, 0x1b207c00, AR_V, n, m);     /* smull */
    a_rrr(j, 1, 0x6b20c000, AR_0, AR_V, AR_V); /* cmp x, w, sxtw */
    a_rrr(j, 0, A_OR, d, AR_0, AR_V);
}
#define e_mul(j, r, s) a_mul(j, a_g(r), a_g(r), a_g(s))
static void e_muli(Jit *j, int r, int s, int32_t v)
{
    a_movi(j, AR_T, (uint32_t)v);
    a_mul(j, a_g(r), a_g(s), AR_T);
}
static void e_mod(Jit *j, int a, int b)
{
    a_rrr(j, 0, 0x1ac00800, AR_V, a_g(a), a_g(b));               /* udiv */
    a_rrr(j, 0, 0x1b008000 | a_g(a) << 10, a_g(JR_TAG), AR_V, a_g(b)); /* msub */
}
#define e_not(j, r) a_rrr(j, 0, A_ORN, a_g(r), AR_0, a_g(r))
#define e_neg(j, r) a_rrr(j, 0, A_SUBS, a_g(r), AR_0, a_g(r))
#define e_cmov(j, cc, d, s) a_rrr(j, 0, 0x1a800000 | (cc) << 12, a_g(d), a_g(s), a_g(d))

#define e_movsd_load(j, x, base, index, disp) a_memx(j, M_D | M_LOAD, 3, a_d(x), base, index, disp)
#define e_movsd_store(j, x, base, index, disp) a_memx(j, M_D | M_STORE, 3, a_d(x), base, index, disp)
#define e_movups_load(j, x, base, index, disp) a_memx(j, M_Q_LOAD, 4, a_d(x), base, index, disp)
#define e_movups_store(j, x, base, index, disp) a_memx(j, M_Q_STORE, 4, a_d(x), base, index, disp)
/* a slot to another one, from F on. Read as its two words: a load of both at once waits for a long time when
   they have just been written one by one. */
static void e_copy16(Jit *j, int32_t from, int32_t to)
{
    int i;
    for (i = 0; i < 16; i += 8) {
        a_memx(j, M_LOAD, 3, AR_V, JR_F, -1, from + i);
        a_memx(j, M_STORE, 3, AR_V, JR_F, -1, to + i);
    }
}
/* d = op(n) for a double or a number in a register */
#define a_f(j, op, d, n) a_rrr(j, 0, op, d, n, 0)
#define e_movaps(j, d, s) a_f(j, 0x1e604000, a_d(d), a_d(s))
enum { XS_ADD, XS_MUL, XS_SUB, XS_DIV, XS_SQRT };
static void e_sd(Jit *j, int op, int d, int s)
{
    static const uint32_t ops[] = { 0x1e602800, 0x1e600800, 0x1e603800, 0x1e601800 };
    if (op == XS_SQRT)
        a_f(j, 0x1e61c000, a_d(d), a_d(s));
    else
        a_rrr(j, 0, ops[op], a_d(d), a_d(d), a_d(s));
}
#define e_ucomi(j, a, b) a_rrr(j, 0, 0x1e602000, 0, a_d(a), a_d(b))
#define e_cvt_i2d(j, w, x, r) a_rrr(j, w, 0x1e620000, a_d(x), a_g(r), 0)
#define e_movq_xr(j, x, r) a_rrr(j, 1, 0x1e670000, a_d(x), a_g(r), 0)
#define e_movq_rx(j, r, x) a_rrr(j, 1, 0x1e660000, a_g(r), a_d(x), 0)
static void e_cvt_m2d(Jit *j, int x, int base, int32_t disp)
{
    a_memx(j, M_LOAD, 2, AR_V, base, -1, disp);
    a_f(j, 0x1e620000, a_d(x), AR_V);
}
#define e_cvt_d2i(j, r, x) a_f(j, 0x1e780000, a_g(r), a_d(x))
static void e_cvt_d2i64(Jit *j, int r, int x)
{
    /* NaN gives 0, which is its int32 too. What is out of the range gives the first or last int64. */
    a_rrr(j, 1, 0x1e780000, a_g(r), a_d(x), 0);
    e4(j, 0xf100041f | a_g(r) << 5);                /* cmp r, 1: an overflow for the first */
    e4(j, 0xba410801 | CC_NO << 12 | a_g(r) << 5);  /* else cmn r, 1: one for the last */
}
#define e_fneg(j, d, s) a_f(j, 0x1e614000, a_d(d), a_d(s))
#define e_fabs(j, d, s) a_f(j, 0x1e60c000, a_d(d), a_d(s))
#define e_round(j, d, s, up) a_f(j, (up) ? 0x1e64c000 : 0x1e654000, a_d(d), a_d(s))
static void e_test_neg0(Jit *j, int x, int g)
{
    a_rrr(j, 1, 0x1e660000, AR_V, a_d(x), 0);
    a_bits(j, A_UBFM64, AR_V, AR_V, 63, 63); /* the sign */
    a_logi(j, 0, A_XOR, AR_V, AR_V, 1);
    a_rrr(j, 0, A_OR, AR_V, AR_V, a_g(g));
    a_cmpi(j, 0, AR_V, 0);
}
static int e_ftruth(Jit *j, int x)
{
    a_f(j, 0x1e60c000, 31, a_d(x)); /* fabs */
    a_f(j, 0x1e602008, 0, 31);    /* fcmp with 0 */
    return CC_FGT;
}

#define e_set(j, cc) a_rrr(j, 0, 0x1a800400 | ((cc) ^ 1) << 12, a_g(R_X), AR_0, AR_0)
#define e_set_feq(j, neg) e_set(j, CC_E ^ (neg))
#define e_set_to(j, r) e_mov(j, 0, r, R_X)

enum { E_U8, E_S8, E_U16, E_S16, E_S32, E_F32, E_F64 };
static void e_load_num(Jit *j, int kind, int r, int base, int index)
{
    static const struct { uint32_t op; uint8_t size; } ops[] = {
        { M_LOAD, 0 }, { M_SX, 0 }, { M_LOAD, 1 }, { M_SX, 1 }, { M_LOAD, 2 }, { M_D | M_LOAD, 2 },
        { M_D | M_LOAD, 3 },
    };
    a_memx(j, ops[kind].op, ops[kind].size, kind >= E_F32 ? a_d(r) : a_g(r), base, index, 0);
    if (kind == E_F32)
        a_f(j, 0x1e22c000, a_d(r), a_d(r)); /* fcvt */
}

static void e_store_num(Jit *j, int kind, int r, int base, int index)
{
    static const uint8_t sizes[] = { 0, 0, 1, 1, 2, 2, 3 };
    int from = kind >= E_F32 ? a_d(r) : a_g(r);
    if (kind == E_F32) {
        a_f(j, 0x1e624000, 31, from); /* fcvt */
        from = 31;
    }
    a_memx(j, (kind >= E_F32 ? M_D : 0) | M_STORE, sizes[kind], from, base, index, 0);
}

static void e_ptr(Jit *j, int r, const void *p)
{
    intptr_t d = (intptr_t)p - (intptr_t)j->rt;
    if (d > -4096 && d < 4096)
        a_addi(j, 1, 0, a_g(r), a_g(R_RT), d);
    else
        e_movp(j, r, p);
}
static int e_at(Jit *j, const void *p, int32_t *disp)
{
    intptr_t d = (intptr_t)p - (intptr_t)j->rt;
    *disp = d;
    if (d >= 0 && d < 16000)
        return JR_RT;
    if (!a_page(j, a_g(R_X), (uintptr_t)p, disp)) {
        e_movp(j, R_X, p);
        *disp = 0;
    }
    return R_X;
}

/* the result of a C function, which has the tag in x1 when it is a value */
static void a_result(Jit *j)
{
    a_rrr(j, 1, A_OR, a_g(R_X), AR_0, 0);
    a_rrr(j, 1, A_OR, a_g(JR_TAG), AR_0, 1);
}
static void e_call(Jit *j, const void *fn)
{
    a_movi(j, AR_V, (uintptr_t)fn);
    e4(j, 0xd63f0000 | AR_V << 5); /* blr */
    a_result(j);
}

/* The place of a jump is the instruction. One with a condition goes less than 1 MiB: what is further
   away is reached through the jump at the place where it goes now, see jit_stub. */
#define A_B 0x14000000
#define A_BL 0x94000000
#define A_BCC 0x54000000
static uint32_t a_jump(Jit *j, uint32_t op)
{
    e4(j, op);
    return j->p - 4 - j->buf;
}
static void e_patch(Jit *j, uint32_t site, uint32_t to)
{
    uint32_t op;
    int32_t d = (int32_t)(to - site) >> 2;
    memcpy(&op, JIT_AT(j, site), 4);
    if ((op & 0xff000000) == A_BCC) {
        if (d < -(1 << 18) || d >= 1 << 18)
            return;
        op = (op & 0xff00001f) | (uint32_t)(d & 0x7ffff) << 5;
    } else {
        if (d < -(1 << 25) || d >= 1 << 25)
            JIT_BUG(j);
        op = (op & 0xfc000000) | (d & 0x3ffffff);
    }
    memcpy(JIT_AT(j, site), &op, 4);
}
static uint32_t e_jcc(Jit *j, int cc) { return a_jump(j, A_BCC | cc); }
static uint32_t e_jmp(Jit *j) { return a_jump(j, A_B); }
static void e_jmp_to(Jit *j, uint32_t to) { e_patch(j, a_jump(j, A_B), to); }
static uint8_t *e_jcc8(Jit *j, int cc) { a_jump(j, A_BCC | cc); return j->p; }
static void e_here8(Jit *j, uint8_t *at) { e_patch(j, at - 4 - j->buf, j->p - j->buf); }

/* The link register has the address to return to until e_called or t_call stores it. */
static void a_push_call(Jit *j) { e4(j, 0xa9bf0000 | AR_SITE << 10 | AR_SP << 5 | AR_LR); }
static void e_site(Jit *j, int64_t n) { a_movi(j, AR_SITE, n); }
static void e_site_gone(Jit *j) { }
/* an entry as of a call from the site n, which nothing returns to */
static void e_virt(Jit *j, int64_t n)
{
    e_site(j, n);
    a_push_call(j);
}
static void e_call_y(Jit *j) { e_patch(j, a_jump(j, A_BL), j->t_call); }
static uint32_t e_call_over(Jit *j) { return a_jump(j, A_BL); }
static void e_called(Jit *j, uint32_t at)
{
    e_patch(j, at, j->p - j->buf);
    a_push_call(j);
}
/* not here: what is at e_called is needed */
static void e_call_to(Jit *j, uint32_t at, uint32_t to) {}
static void e_ret(Jit *j)
{
    e4(j, 0xa8c10000 | AR_SITE << 10 | AR_SP << 5 | AR_LR);
    e4(j, 0xd65f0000 | AR_LR << 5);
}

/* as on amd64 */
#define JIT_SUB_ODD 0
static void e_sub(Jit *j, uint32_t to) { e_patch(j, a_jump(j, A_BL), to); }
#define e_sub_in(j) a_push_call(j)
#define e_sub_out(j) e_ret(j)

/* JIT_SHADOW is for tests, because an emulator always runs what is in memory: a copy of the code as
   it was at the last flush, which must be equal to the code before that runs. */
#ifdef JIT_SHADOW
static uint8_t jit_shadow[JIT_BLOCKS][JIT_BLOCK];
static uint32_t jit_shadow_end[JIT_BLOCKS][2];
static int jit_shadow_block(Jit *j, const uint8_t *p)
{
    int i = 0;
    while (p < j->block[i] || p >= j->block[i] + JIT_BLOCK)
        i++;
    return i;
}
static void jit_shadow_copy(Jit *j, uint32_t from, uint32_t size)
{
    uint8_t *p = JIT_AT(j, from);
    int i = jit_shadow_block(j, p);
    memcpy(jit_shadow[i] + (p - j->block[i]), p, size);
}
static void jit_shadow_check(Jit *j)
{
    static const uint8_t *last;
    int i;
    /* code only changes together with a new piece */
    if (j->p == last)
        return;
    last = j->p;
    jit_shadow_end[j->in][0] = j->p - j->block[j->in];
    jit_shadow_end[j->in][1] = j->cold_p - j->block[j->in];
    for (i = 0; i < j->nuse; i++) {
        if (memcmp(jit_shadow[i], j->block[i], jit_shadow_end[i][0]) ||
            memcmp(jit_shadow[i] + JIT_BLOCK_COLD, j->block[i] + JIT_BLOCK_COLD,
                   jit_shadow_end[i][1] - JIT_BLOCK_COLD))
            abort();
    }
}
#endif

#ifdef JIT_STRICT
/* a test on Linux: as on macOS, machine code can not be changed while it runs, and the other way around */
static void jit_strict(int protect)
{
    register uintptr_t x0 __asm__("x0") = (uintptr_t)region_start() + REGION_ALIGNMENT - (64 << 20);
    register uintptr_t x1 __asm__("x1") = 64 << 20;
    register uintptr_t x2 __asm__("x2") = protect ? 5 : 3;
    register uintptr_t x8 __asm__("x8") = 226; /* mprotect */
    __asm__ volatile("svc 0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
    if (x0)
        abort();
}
#endif

/* asks for the functions of the system that machine code needs */
static void jit_system(void)
{
    STATE->code_protect = (void (*)(int))(uintptr_t)host(HOST_CODE_FUNCTION, CODE_PROTECT, 0, 0, 0);
#ifdef JIT_STRICT
    STATE->code_protect = jit_strict;
#endif
    STATE->code_flush = host(HOST_CODE_FUNCTION, CODE_FLUSH, 0, 0, 0);
}
/* Machine code can only change between these two, and can not run there. */
static void jit_unlock(void)
{
    if (STATE->code_protect) {
        STATE->code_protect(0);
        STATE->code_writing = true;
    }
}
static void jit_lock(void)
{
    if (STATE->code_protect) {
        STATE->code_writing = false;
        STATE->code_protect(1);
    }
}

/* The processor can have read instructions before they were written. This thread runs the new ones
   after this, and another one after the isb in entry.S. */
static void e_flush(Jit *j, uint32_t from, uint32_t size)
{
    uintptr_t a = (uintptr_t)JIT_AT(j, from), end = a + size, p;
    uint64_t ctr;
    int line;
    if (STATE->code_flush) {
        if (STATE->code_flush == FLUSH_IN_GO)
            host(HOST_FLUSH_CODE, a, size, 0, 0);
        else
            ((void (*)(void *, size_t))STATE->code_flush)((void *)a, size);
        return;
    }
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    line = 4 << (ctr >> 16 & 15);
    for (p = a & -(uintptr_t)line; p < end; p += line)
        __asm__ volatile("dc cvau, %0" : : "r"(p) : "memory");
    __asm__ volatile("dsb ish" : : : "memory");
    line = 4 << (ctr & 15);
    for (p = a & -(uintptr_t)line; p < end; p += line)
        __asm__ volatile("ic ivau, %0" : : "r"(p) : "memory");
    __asm__ volatile("dsb ish\n\tisb" : : : "memory");
#ifdef JIT_SHADOW
    jit_shadow_copy(j, from, size);
#endif
}

static void jit_left(Jit *j, JSValue *F, int64_t *sp);
static void jit_headers(Jit *j, JSValue *F, int64_t *sp);
static uint64_t jit_stub(Jit *j, uint32_t id, JSValue *F, uint64_t *save);

static void e_help(Jit *j, const void *fn)
{
    a_movi(j, AR_FN, (uintptr_t)fn);
    e_patch(j, a_jump(j, A_BL), jit_help_at(j, fn));
    a_result(j);
}

/* two registers at sp + disp */
static void a_pair(Jit *j, uint32_t op, int a, int b, int disp)
{
    e4(j, op | (disp >> 3 & 127) << 15 | b << 10 | AR_SP << 5 | a);
}
#define A_STP 0xa9000000
#define A_LDP 0xa9400000
#define a_br(j, r) e4(j, 0xd61f0000 | (r) << 5)
#define a_sp_to(j, r) a_addi(j, 1, 0, r, AR_SP, 0)

/* JSRuntime.call_depth, from the machine stack in a thunk, which goes to x10 */
static void e_depth(Jit *j)
{
    e_movp(j, R_X, j);
    a_memx(j, M_LOAD, 3, a_g(R_X), R_X, -1, offsetof(Jit, top));
    a_sp_to(j, 10);
    a_addi(j, 1, 0, a_g(R_X), a_g(R_X), 8);
    a_rrr(j, 1, A_SUB, a_g(R_X), a_g(R_X), 10);
    a_bits(j, A_UBFM64, a_g(R_X), a_g(R_X), 4, 63); /* lsr 4 */
    e_store(j, 0, R_X, R_RT, offsetof(JSRuntime, call_depth));
}
#define JIT_LATE_SP(sp) (sp)

static void jit_thunks(Jit *j)
{
    static const uint8_t saved[] = { 29, AR_LR, 19, 20, 21, 22, 23, 24, 25, 26, 27, 27 };
    static const uint8_t args[] = { 0, 1, 2, 3, 4, AR_FN, AR_LR, AR_LR };
    int i, r;
    uint32_t ret, over, out;
    uint8_t *at, *back;
    j->t_call = j->p - j->buf;
    a_push_call(j);
    a_br(j, a_g(R_Y));

    j->enter = (void *)j->p;
    a_addi(j, 1, 0, AR_SP, AR_SP, -96);
    for (i = 0; i < 12; i += 2)
        a_pair(j, A_STP, saved[i], saved[i + 1], i * 8);
    a_rrr(j, 1, A_OR, a_g(R_RT), AR_0, 0);
    a_rrr(j, 1, A_OR, a_g(R_SF), AR_0, 1);
    a_rrr(j, 1, A_OR, a_g(R_F), AR_0, 2);
    /* x3, the code to run, is JR_Y and stays */
    a_sp_to(j, 10);
    e_movp(j, R_X, j);
    a_memx(j, M_STORE, 3, 10, R_X, -1, offsetof(Jit, rsp));
    /* as on amd64, see there */
    a_memx(j, M_LOAD, 2, 12, R_RT, -1, offsetof(JSRuntime, call_depth));
    a_rrr(j, 1, A_ADD | 4 << 10, 10, 10, 12); /* lsl 4 */
    a_addi(j, 1, 0, 10, 10, -24);
    a_memx(j, M_STORE, 3, 10, R_X, -1, offsetof(Jit, top));
    a_memx(j, M_LOAD, 2, 12, R_RT, -1, offsetof(JSRuntime, max_call_depth));
    a_rrr(j, 1, A_SUB | 4 << 10, 10, 10, 12);
    a_addi(j, 1, 0, 10, 10, 8);
    a_memx(j, M_STORE, 3, 10, R_RT, -1, offsetof(JSRuntime, jit_sp));
    /* the return of the first frame, as if a call had been here */
    e_site(j, -1);
    over = e_call_over(j);
    back = j->p;
    ret = e_jmp(j);
    e_called(j, over);
    a_br(j, a_g(R_Y));

    for (r = 0; r < 5; r++) {
        j->t_exit[r] = j->p - j->buf;
        e_movp(j, R_Y, j);
        e_store(j, 1, R_F, R_Y, offsetof(Jit, F));
        e_stim(j, 0, R_Y, -1, offsetof(Jit, why), r);
        if (r != JIT_RETURN) {
            e_store(j, 1, R_X, R_Y, offsetof(Jit, at));
            e_mov(j, 1, R_A0, R_Y);
            e_mov(j, 1, R_A1, R_F);
            a_sp_to(j, 2);
            e_call(j, jit_left);
            e_movp(j, R_Y, j);
            e_load(j, 1, R_X, R_Y, offsetof(Jit, at));
            /* as on amd64: back to the place after the call above with a return */
            e_site(j, -2);
            a_movi(j, AR_LR, (uintptr_t)back);
            e4(j, 0xd65f0000 | AR_LR << 5);
            continue;
        }
        out = j->p - j->buf;
        a_rrr(j, 1, A_OR, 0, AR_0, a_g(R_X));
        e_movp(j, R_Y, j);
        a_memx(j, M_LOAD, 3, 10, R_Y, -1, offsetof(Jit, rsp));
        a_addi(j, 1, 0, AR_SP, 10, 0);
        for (i = 0; i < 10; i += 2)
            a_pair(j, A_LDP, saved[i], saved[i + 1], i * 8);
        a_mem(j, M_LOAD, 3, saved[10], AR_SP, 80);
        a_addi(j, 1, 0, AR_SP, AR_SP, 96);
        e4(j, 0xd65f0000 | AR_LR << 5);
    }
    /* the first frame has returned, or this leaves */
    j->t_return = j->p - j->buf;
    e_patch(j, ret, j->t_return);
    a_cmpi(j, 1, AR_SITE, -1);
    e_patch(j, e_jcc(j, CC_NE), out);
    e_movp(j, R_Y, j);
    e_store(j, 1, R_X, R_Y, offsetof(Jit, ret));
    e_store(j, 1, JR_TAG, R_Y, offsetof(Jit, ret) + 8);
    e_jmp_to(j, j->t_exit[JIT_RETURN]);
    j->t_frame = j->p - j->buf;
    e_load(j, 1, R_X, R_F, offsetof(RVHeader, rf));
    e_lea(j, 1, R_X, R_X, offsetof(RVFunc, code));
    e_jmp_to(j, j->t_exit[JIT_FRAME]);

    /* the helper in AR_FN, which returns to the piece */
    j->t_late = j->p - j->buf;
    e_depth(j);
    e_movp(j, R_X, j);
    a_memx(j, M_STORE, 3, a_g(R_F), R_X, -1, offsetof(Jit, late.F));
    a_memx(j, M_STORE, 3, 10, R_X, -1, offsetof(Jit, late.sp));
    a_br(j, AR_FN);
    j->t_help = j->p - j->buf;
    e_depth(j);
    a_mem(j, M_LOAD, 3, a_g(R_X), AR_SP, 8);
    a_cmpi(j, 1, a_g(R_X), 0);
    at = e_jcc8(j, CC_S);
    a_addi(j, 1, 0, AR_SP, AR_SP, -64);
    for (i = 0; i < 8; i += 2)
        a_pair(j, A_STP, args[i], args[i + 1], i * 8);
    e_movp(j, R_A0, j);
    e_mov(j, 1, R_A1, R_F);
    a_addi(j, 1, 0, 2, AR_SP, 64);
    e_call(j, jit_headers);
    for (i = 0; i < 6; i += 2)
        a_pair(j, A_LDP, args[i], args[i + 1], i * 8);
    a_mem(j, M_LOAD, 3, AR_LR, AR_SP, 48);
    a_addi(j, 1, 0, AR_SP, AR_SP, 64);
    e_here8(j, at);
    a_br(j, AR_FN);
    for (r = 0; r < countof(j->t_quick); r++) {
        j->t_quick[r] = j->p - j->buf;
        a_addi(j, 1, 0, AR_SP, AR_SP, -64);
        for (i = 0; i < 8; i += 2)
            a_pair(j, A_STP, args[i], args[i + 1], i * 8);
        e_call(j, jit_quick[r]);
        e_alu(j, 0, X_TEST, R_X, R_X);
        at = e_jcc8(j, CC_NE);
        for (i = 0; i < 6; i += 2)
            a_pair(j, A_LDP, args[i], args[i + 1], i * 8);
        a_mem(j, M_LOAD, 3, AR_LR, AR_SP, 48);
        a_addi(j, 1, 0, AR_SP, AR_SP, 64);
        e_jmp_to(j, j->t_help);
        e_here8(j, at);
        a_mem(j, M_LOAD, 3, AR_LR, AR_SP, 48);
        a_addi(j, 1, 0, AR_SP, AR_SP, 64);
        a_movi(j, 0, 0);
        a_br(j, AR_LR);
    }

    /* the number of the stub is in JR_Y */
    j->t_stub = j->p - j->buf;
    a_addi(j, 1, 0, AR_SP, AR_SP, -256);
    for (r = 0; r < 16; r++) {
        if (((JR_GPRS | 1u << R_X) >> r) & 1)
            e_store(j, 1, r, R_SP, r * 8);
        if (JR_XMMS >> r & 1)
            e_movsd_store(j, r, R_SP, -1, 128 + r * 8);
    }
    e_movp(j, R_A0, j);
    e_mov(j, 0, R_A1, R_Y);
    e_mov(j, 1, R_A2, R_F);
    a_sp_to(j, a_g(JR_A3));
    e_call(j, jit_stub);
    a_rrr(j, 1, A_OR, 10, AR_0, a_g(R_X));
    for (r = 0; r < 16; r++) {
        if (((JR_GPRS | 1u << R_X) >> r) & 1)
            e_load(j, 1, r, R_SP, r * 8);
        if (JR_XMMS >> r & 1)
            e_movsd_load(j, r, R_SP, -1, 128 + r * 8);
    }
    a_addi(j, 1, 0, AR_SP, AR_SP, 256);
    a_br(j, 10);
}

/* qjs: the code of the second tier of the JIT for amd64, see regvm-opt.h. */

#define OJ (o->j)
#define OSP(v) (o->spill[v] * 8)

/* reg, [base + index * 2^scale + disp] */
static void o_mem(Jit *j, int pfx, int w, int op, int reg, int base, int index, int scale, int32_t disp)
{
    int mod = disp == 0 && (base & 7) != RBP ? 0 : disp == (int8_t)disp ? 1 : 2;
    if (index < 0) {
        e_rmx(j, pfx, w, op, reg, base, -1, disp);
        return;
    }
    e_op(j, pfx, w, op, reg, index, base);
    e1(j, mod << 6 | (reg & 7) << 3 | 4);
    e1(j, scale << 6 | (index & 7) << 3 | (base & 7));
    if (mod == 1)
        e1(j, disp);
    else if (mod == 2)
        e4(j, disp);
}

/* ---- where values are ---- */

/* the value v in a general register: its own, or t. No change of the flags but for 0. */
static int o_g(Opt *o, int v, int t)
{
    const OI *p = &o->i[v];
    if (p->op == O_KI) {
        e_mov32(OJ, t, (uint32_t)p->imm);
        return t;
    }
    if (p->op == O_KO) {
        if (p->imm)
            e_ptr(OJ, t, (const void *)(intptr_t)p->imm);
        else
            e_mov32(OJ, t, 0);
        return t;
    }
    if (o->reg[v] < 32)
        return o->reg[v];
    e_load(OJ, p->t >= T_OBJ, t, JR_SP, OSP(v));
    return t;
}
static int o_x(Opt *o, int v, int t)
{
    if (o->reg[v] < 32)
        return o->reg[v];
    e_movsd_load(OJ, t, JR_SP, -1, OSP(v));
    return t;
}
/* where the result v is made, and its way to the stack when it is there */
static int o_dst(Opt *o, int v, int t) { return o->reg[v] < 32 ? o->reg[v] : t; }
static void o_done(Opt *o, int v, int r)
{
    if (o->reg[v] < 32) {
        if (o->i[v].t == T_F64) {
            if (r != o->reg[v])
                e_movaps(OJ, o->reg[v], r);
        } else if (r != o->reg[v]) {
            e_mov(OJ, o->i[v].t >= T_OBJ, o->reg[v], r);
        }
    } else if (o->i[v].t == T_F64) {
        e_movsd_store(OJ, r, JR_SP, -1, OSP(v));
    } else {
        e_store(OJ, 1, r, JR_SP, OSP(v));
    }
}
static BOOL o_imm(const Opt *o, int v) { return o->i[v].op == O_KI; }

/* ---- jumps ---- */

static void o_site(Opt *o, int *list, uint32_t at)
{
    if (o->nsite == OPT_SITES) {
        opt_refuse(o, "many jumps");
        return;
    }
    o->site[o->nsite].at = at;
    o->site[o->nsite].next = *list;
    *list = o->nsite++;
}
static void o_patch(Opt *o, int list, uint32_t to)
{
    for (; list >= 0; list = o->site[list].next)
        e_patch(OJ, o->site[list].at, to);
}
/* the way out with the state snap */
static int *o_exit(Opt *o, int snap, int fb, uint32_t pc)
{
    int i;
    if (o->snap[snap].inside == 2) {
        fb = FB_REACH;
        pc = o->snap[snap].pc;
    }
    for (i = o->nex - 1; i >= 0 && i > o->nex - 12; i--) {
        if (o->ex[i].snap == snap && o->ex[i].fb == fb && o->ex[i].fbpc == pc && !o->ex[i].undo)
            return &o->ex[i].site;
    }
    if (o->nex == OPT_EXITS) {
        opt_refuse(o, "many exits");
        return &o->ex[0].site;
    }
    memset(&o->ex[o->nex], 0, sizeof(o->ex[0]));
    o->ex[o->nex].snap = snap;
    o->ex[o->nex].fb = fb;
    o->ex[o->nex].fbpc = pc;
    o->ex[o->nex].site = -1;
    return &o->ex[o->nex++].site;
}
static void o_fail(Opt *o, const OI *p, int cc)
{
    o_site(o, o_exit(o, p->snap, p->fb, p->fbpc), e_jcc(OJ, cc));
}
static int *o_target(Opt *o, int t) { return t < 0 ? o_exit(o, ~t, 0, 0) : &o->ib[t].site; }

/* ---- instructions ---- */

/* compares for the bool v. Returns the condition for true, or -1 for an equality of doubles, which needs two. */
static int o_compare(Opt *o, int v)
{
    static const uint8_t icc[] = { CC_L, CC_LE, CC_G, CC_GE, CC_E, CC_NE };
    const OI *p = &o->i[v];
    int rel = p->imm & 15, a, b;
    if (p->op == O_TRUTH) {
        a = o_x(o, p->a, 1);
        return e_ftruth(OJ, a);
    }
    if (p->op == O_ICMP) {
        int w = p->imm >> 4 & 1;
        a = o_g(o, p->a, RAX);
        if (o_imm(o, p->b)) {
            if (o->i[p->b].imm == 0)
                e_alu(OJ, 0, X_TEST, a, a);
            else
                e_alui(OJ, 0, X_CMP, a, (int32_t)o->i[p->b].imm);
        } else if (o->reg[p->b] >= 32) {
            e_cmpm(OJ, w, a, JR_SP, OSP(p->b));
        } else {
            e_alu(OJ, w, X_CMP, a, o_g(o, p->b, RCX));
        }
        return icc[rel];
    }
    a = o_x(o, p->a, 0);
    b = o_x(o, p->b, 1);
    if (rel == OC_LT || rel == OC_LE)
        e_ucomi(OJ, b, a);
    else
        e_ucomi(OJ, a, b);
    return rel >= OC_EQ ? -1 : rel == OC_LT || rel == OC_GT ? CC_A : CC_AE;
}
/* a jump when the bool v is as sense */
static void o_branch(Opt *o, int v, BOOL sense, int *list)
{
    int cc;
    if (!o->i[v].fused) {
        int r = o_g(o, v, RAX);
        e_alu(OJ, 0, X_TEST, r, r);
        o_site(o, list, e_jcc(OJ, sense ? CC_NE : CC_E));
        return;
    }
    cc = o_compare(o, v);
    if (cc >= 0) {
        o_site(o, list, e_jcc(OJ, sense ? cc : cc ^ 1));
        return;
    }
    if ((o->i[v].imm & 15) == OC_NE)
        sense = !sense;
    if (sense) {
        uint8_t *at = e_jcc8(OJ, CC_P);
        o_site(o, list, e_jcc(OJ, CC_E));
        e_here8(OJ, at);
    } else {
        o_site(o, list, e_jcc(OJ, CC_NE));
        o_site(o, list, e_jcc(OJ, CC_P));
    }
}

/* the index of an element of 16 bytes: RCX is twice the number then */
static int o_index16(Opt *o, int idx, int *scale, int32_t *disp)
{
    int r;
    *scale = 3;
    if (idx < 0)
        return -1;
    if (o_imm(o, idx)) {
        *disp += (int32_t)o->i[idx].imm * 16;
        return -1;
    }
    r = o_g(o, idx, RCX);
    o_mem(OJ, 0, 0, 0x8d, RCX, r, r, 0, 0);
    return RCX;
}

/* the registers that are needed after the instruction v at pos, and that a call in C changes */
static int o_save(Opt *o, int v, int pos, uint32_t *gr, uint32_t *xr)
{
    uint32_t g = 0, x = 0;
    int i, n, r, at;
    for (i = 0; i < o->ni; i++) {
        if (i != v && o->i[i].live && o->reg[i] >= 0 && o->reg[i] < 32 && o->from[i] < pos &&
            o->to[i] >= pos + (o->i[v].op != O_PUSH)) {
            if (o->i[i].t == T_F64)
                x |= 1u << o->reg[i];
            else
                g |= 1u << o->reg[i];
        }
    }
    g &= ~JR_SAVED;
    n = (__builtin_popcount(g) + __builtin_popcount(x) + 1) & ~1;
    if (n)
        e_alui(OJ, 1, X_SUB, JR_SP, n * 8);
    for (r = at = 0; r < 16; r++) {
        if (g >> r & 1)
            e_store(OJ, 1, r, JR_SP, 8 * at++);
        if (x >> r & 1)
            e_movsd_store(OJ, r, JR_SP, -1, 8 * at++);
    }
    *gr = g;
    *xr = x;
    return n;
}
static void o_restore(Opt *o, int n, uint32_t g, uint32_t x)
{
    int r, at;
    for (r = at = 0; r < 16; r++) {
        if (g >> r & 1)
            e_load(OJ, 1, r, JR_SP, 8 * at++);
        if (x >> r & 1)
            e_movsd_load(OJ, r, JR_SP, -1, 8 * at++);
    }
    if (n)
        e_alui(OJ, 1, X_ADD, JR_SP, n * 8);
}

static void o_math(Opt *o, int v, int pos)
{
    const OI *p = &o->i[v];
    uint32_t g, x;
    int r, n, a = o_x(o, p->a, 0), b = p->b >= 0 ? o_x(o, p->b, 1) : -1;
    e_movq_rx(OJ, RAX, a);
    if (b >= 0)
        e_movq_rx(OJ, RCX, b);
    n = o_save(o, v, pos, &g, &x);
    e_mov(OJ, 1, RDI, RAX);
    if (b >= 0)
        e_mov(OJ, 1, RSI, RCX);
    else
        e_movi(OJ, RSI, (uint64_t)p->imm);
    e_movp(OJ, RDX, OJ->ctx);
    e_call(OJ, b >= 0 ? (const void *)(intptr_t)p->imm : (const void *)jl_math1);
    o_restore(o, n, g, x);
    r = o_dst(o, v, 0);
    e_movq_xr(OJ, r, RAX);
    o_done(o, v, r);
}

static void o_later(Opt *o, int v, uint32_t at, int base, int index, int pos)
{
    if (o->nslow == countof(o->slow)) {
        opt_refuse(o, "many slow ways");
        return;
    }
    o->slow[o->nslow].at = at;
    o->slow[o->nslow].back = OJ->p - OJ->buf;
    o->slow[o->nslow].i = v;
    o->slow[o->nslow].base = base;
    o->slow[o->nslow].index = index;
    o->slow[o->nslow].pos = pos;
    o->nslow++;
}

/* The value v goes to base + index * 8 + disp with its tag and a reference. t: a register that is free, not
   one of the address. */
static void o_put(Opt *o, int v, int base, int index, int32_t disp, int t)
{
    const OI *p = &o->i[v];
    int sc = index < 0 ? 0 : 3;
    if (p->t == T_ON) {
        uint8_t *null, *over;
        int r = o_g(o, v, t);
        o_mem(OJ, 0, 1, 0x89, r, base, index, sc, disp);
        e_alu(OJ, 1, X_TEST, r, r);
        null = e_jcc8(OJ, CC_E);
        jit_incref(OJ, r);
        o_mem(OJ, 0, 1, 0xc7, 0, base, index, sc, disp + 8);
        e4(OJ, JS_TAG_OBJECT);
        over = e_jmp8(OJ);
        e_here8(OJ, null);
        o_mem(OJ, 0, 1, 0xc7, 0, base, index, sc, disp + 8);
        e4(OJ, JS_TAG_NULL);
        e_here8(OJ, over);
        return;
    }
    if (p->t == T_F64) {
        o_mem(OJ, 0xf2, 0, 0x111, o_x(o, v, 0), base, index, sc, disp);
    } else if (o_imm(o, v)) {
        o_mem(OJ, 0, 1, 0xc7, 0, base, index, sc, disp);
        e4(OJ, (uint32_t)p->imm);
    } else if (p->t != T_NULL && p->t != T_UNDEF) {
        int r = o_g(o, v, t);
        if (p->t >= T_OBJ)
            jit_incref(OJ, r);
        o_mem(OJ, 0, 1, 0x89, r, base, index, sc, disp);
    } else {
        /* a test of null and undefined reads the 0 */
        o_mem(OJ, 0, 1, 0xc7, 0, base, index, sc, disp);
        e4(OJ, 0);
    }
    o_mem(OJ, 0, 1, 0xc7, 0, base, index, sc, disp + 8);
    e4(OJ, jt_tag[p->t]);
}
/* the reference that the value there has is given back: it is not the last one */
static void o_drop(Opt *o, const OI *p, int base, int index, int32_t disp, int t)
{
    uint8_t *at;
    o_mem(OJ, 0, 0, 0x83, 7, base, index, index < 0 ? 0 : 3, disp + 8);
    e1(OJ, 0);
    at = e_jcc8(OJ, CC_NS);
    o_mem(OJ, 0, 1, 0x8b, t, base, index, index < 0 ? 0 : 3, disp);
    e_alumi(OJ, 0, X_CMP, t, -1, -4, 1);
    o_fail(o, p, CC_LE);
    e_decm(OJ, t, -4);
    e_here8(OJ, at);
}

/* a new element at the end of an array, or a store to one that is there */
static void o_push(Opt *o, int v, int pos)
{
    Jit *j = o->j;
    const OI *p = &o->i[v];
    uint32_t m = jit_layout.extensible | jit_layout.fast_array;
    uint32_t in = 0, end = 0;
    int a = o_g(o, p->a, RAX);
    if (a != RAX)
        e_mov(j, 1, RAX, a);
    if (p->b >= 0) {
        /* the index is in RDX */
        int b = o_g(o, p->b, RDX);
        if (b != RDX)
            e_mov(j, 0, RDX, b);
        e_cmpm(j, 0, RDX, RAX, offsetof(JSObject, u.array.count));
        in = e_jcc(j, CC_B);
        o_fail(o, p, CC_NE);
    }
    e_load(j, 0, RCX, RAX, jit_layout.at);
    e_alui(j, 0, X_AND, RCX, m);
    e_alui(j, 0, X_CMP, RCX, m);
    o_fail(o, p, CC_NE);
    e_ptr(j, RCX, (const void *)(intptr_t)p->imm);
    e_testm(j, RCX, jit_layout.at, jit_layout.std_proto);
    o_fail(o, p, CC_E);
    e_load(j, 1, RCX, RAX, offsetof(JSObject, prop));
    e_alumi(j, 0, X_CMP, RCX, -1, 8, JS_TAG_INT);
    o_fail(o, p, CC_NE);
    e_load(j, 0, RCX, RCX, 0);
    e_cmpm(j, 0, RCX, RAX, offsetof(JSObject, u.array.count));
    o_fail(o, p, CC_NE);
    e_cmpm(j, 0, RCX, RAX, offsetof(JSObject, u.array.u1.size));
    o_later(o, v, e_jcc(j, CC_AE), a, -1, pos);
    e_load(j, 1, RDX, RAX, offsetof(JSObject, prop));
    e_incm(j, RDX, 0);
    e_load(j, 1, RDX, RAX, offsetof(JSObject, u.array.u.values));
    e_incm(j, RAX, offsetof(JSObject, u.array.count));
    o_mem(j, 0, 0, 0x8d, RCX, RCX, RCX, 0, 0);
    if (p->b >= 0) {
        end = e_jmp(j);
        e_patch(j, in, j->p - j->buf);
        e_mov(j, 0, RCX, RDX);
        o_mem(j, 0, 0, 0x8d, RCX, RCX, RCX, 0, 0);
        e_load(j, 1, RDX, RAX, offsetof(JSObject, u.array.u.values));
        o_drop(o, p, RDX, RCX, 0, RAX);
        e_patch(j, end, j->p - j->buf);
    }
    o_put(o, p->c, RDX, RCX, 0, RAX);
}

static void o_ins(Opt *o, int v, int pos)
{
    Jit *j = o->j;
    const OI *p = &o->i[v];
    int a, b, d, scale = 0, ix, n;
    int32_t disp;
    switch (p->op) {
    case O_NOP: case O_KI: case O_KU: case O_KO: case O_PHI: break;
    case O_KP:
        d = o_dst(o, v, RAX);
        e_movp(j, d, (const void *)(intptr_t)p->imm);
        o_done(o, v, d);
        break;
    case O_KD:
        d = o_dst(o, v, 0);
        if (!p->imm) {
            e_rr(j, 0, 0, 0x157, d, d);
        } else {
            e_movi(j, RAX, (uint64_t)p->imm);
            e_movq_xr(j, d, RAX);
        }
        o_done(o, v, d);
        break;
    case O_SLOT: {
        int h = ((int)p->imm + j->lo - j->base) * 16;
        d = o_dst(o, v, p->t == T_F64 ? 0 : RAX);
        if (p->t == T_F64)
            e_movsd_load(j, d, JR_F, -1, h);
        else
            e_load(j, p->t >= T_OBJ, d, JR_F, h);
        o_done(o, v, d);
        break;
    }
    case O_ADD: case O_SUB: case O_AND: case O_OR: case O_XOR: {
        int op = p->op == O_ADD ? X_ADD : p->op == O_SUB ? X_SUB : p->op == O_AND ? X_AND : p->op == O_OR ? X_OR : X_XOR;
        int ca = p->a, cb = p->b;
        BOOL check = p->snap >= 0;
        d = o_dst(o, v, RAX);
        if (o_imm(o, ca) && p->op != O_SUB) {
            n = ca;
            ca = cb;
            cb = n;
        }
        a = o_g(o, ca, RAX);
        if (o_imm(o, cb)) {
            int32_t k = (int32_t)o->i[cb].imm;
            if (!check && a != d && (op == X_ADD || (op == X_SUB && k != INT32_MIN))) {
                e_lea(j, 0, d, a, op == X_ADD ? k : -k);
                o_done(o, v, d);
                break;
            }
            if (a != d)
                e_mov(j, 0, d, a);
            if (k || check || op == X_AND)
                e_alui(j, 0, op, d, k);
        } else {
            b = o_g(o, cb, RCX);
            if (b == d && a != d) {
                if (op == X_SUB) {
                    e_mov(j, 0, RCX, b);
                    b = RCX;
                    e_mov(j, 0, d, a);
                } else {
                    b = a;
                }
            } else if (a != d) {
                e_mov(j, 0, d, a);
            }
            e_alu(j, 0, op, d, b);
        }
        if (check) {
            int *s, e;
            if (d == o->reg[ca] && !o_imm(o, ca)) {
                /* the way out takes it back */
                if (o->nex == OPT_EXITS) {
                    opt_refuse(o, "many exits");
                    break;
                }
                e = o->nex++;
                memset(&o->ex[e], 0, sizeof(o->ex[0]));
                o->ex[e].snap = p->snap;
                o->ex[e].fb = p->fb;
                o->ex[e].fbpc = p->fbpc;
                o->ex[e].undo = p->op;
                o->ex[e].ua = d;
                o->ex[e].ub = cb;
                o->ex[e].site = -1;
                s = &o->ex[e].site;
            } else {
                s = o_exit(o, p->snap, p->fb, p->fbpc);
            }
            o_site(o, s, e_jcc(j, CC_O));
        }
        o_done(o, v, d);
        break;
    }
    case O_MUL:
        a = o_g(o, p->a, RAX);
        if (o_imm(o, p->b)) {
            e_muli(j, RAX, a, (int32_t)o->i[p->b].imm);
            b = -1;
        } else {
            b = o_g(o, p->b, RCX);
            if (a != RAX)
                e_mov(j, 0, RAX, a);
            e_mul(j, RAX, b);
        }
        if (!(p->flag & OI_WRAP))
            o_fail(o, p, CC_MUL_O);
        if (!(p->flag & OI_NZ)) {
            uint8_t *at;
            e_alu(j, 0, X_TEST, RAX, RAX);
            at = e_jcc8(j, CC_NE);
            if (b < 0) {
                /* 0 * k is -0 when k is below 0, and k * 0 when the other one is */
                if (o->i[p->b].imm < 0)
                    o_site(o, o_exit(o, p->snap, p->fb, p->fbpc), e_jmp(j));
                else if (o->i[p->b].imm == 0) {
                    a = o_g(o, p->a, RCX);
                    e_alu(j, 0, X_TEST, a, a);
                    o_fail(o, p, CC_S);
                }
            } else {
                a = o_g(o, p->a, RAX);
                if (a != RAX)
                    e_mov(j, 0, RAX, a);
                e_or_test(j, RAX, b);
                o_fail(o, p, CC_S);
                e_movi(j, RAX, 0);
            }
            e_here8(j, at);
        }
        o_done(o, v, RAX);
        break;
    case O_SHL: case O_SHR: case O_SAR:
        n = p->op == O_SHL ? X_SHL : p->op == O_SHR ? X_SHR : X_SAR;
        if (o_imm(o, p->b)) {
            d = o_dst(o, v, RAX);
            a = o_g(o, p->a, d);
            if (a != d)
                e_mov(j, 0, d, a);
            if (o->i[p->b].imm & 31)
                e_shift(j, n, d, o->i[p->b].imm & 31);
            o_done(o, v, d);
            break;
        }
        b = o_g(o, p->b, RCX);
        if (b != RCX)
            e_mov(j, 0, RCX, b);
        a = o_g(o, p->a, RAX);
        if (a != RAX)
            e_mov(j, 0, RAX, a);
        e_shiftcl(j, n, RAX);
        o_done(o, v, RAX);
        break;
    case O_NEG:
        a = o_g(o, p->a, RAX);
        if (a != RAX)
            e_mov(j, 0, RAX, a);
        e_alu(j, 0, X_TEST, RAX, RAX);
        o_fail(o, p, CC_E);
        e_neg(j, RAX);
        o_fail(o, p, CC_O);
        o_done(o, v, RAX);
        break;
    case O_NOT:
        a = o_g(o, p->a, RAX);
        d = o_dst(o, v, RAX);
        if (a != d)
            e_mov(j, 0, d, a);
        e_not(j, d);
        o_done(o, v, d);
        break;
    case O_IMOD:
        a = o_g(o, p->a, RAX);
        if (o->i[p->a].lo < 0) {
            e_alu(j, 0, X_TEST, a, a);
            o_fail(o, p, CC_S);
        }
        if (o_imm(o, p->b) && o->i[p->b].imm > 0 && !(o->i[p->b].imm & (o->i[p->b].imm - 1))) {
            if (a != RAX)
                e_mov(j, 0, RAX, a);
            e_alui(j, 0, X_AND, RAX, (int32_t)o->i[p->b].imm - 1);
            o_done(o, v, RAX);
            break;
        }
        b = o_g(o, p->b, RCX);
        if (o->i[p->b].lo <= 0) {
            e_alu(j, 0, X_TEST, b, b);
            o_fail(o, p, CC_LE);
        }
        e_mod(j, a, b);
        o_done(o, v, RDX);
        break;
    case O_POS:
        a = o_g(o, p->a, RAX);
        if (p->snap >= 0) {
            e_alu(j, 0, X_TEST, a, a);
            o_fail(o, p, CC_S);
        }
        o_done(o, v, a);
        break;
    case O_MIN: case O_MAX:
        a = o_g(o, p->a, RAX);
        b = o_g(o, p->b, RCX);
        if (a != RAX)
            e_mov(j, 0, RAX, a);
        e_alu(j, 0, X_CMP, RAX, b);
        e_cmov(j, p->op == O_MAX ? CC_L : CC_G, RAX, b);
        o_done(o, v, RAX);
        break;
    case O_ABS:
        a = o_g(o, p->a, RCX);
        e_mov(j, 0, RAX, a);
        e_neg(j, RAX);
        o_fail(o, p, CC_O);
        e_cmov(j, CC_S, RAX, a);
        o_done(o, v, RAX);
        break;
    case O_I2D: case O_U2D:
        a = o_g(o, p->a, RAX);
        d = o_dst(o, v, 0);
        e_cvt_i2d(j, p->op == O_U2D, d, a);
        o_done(o, v, d);
        break;
    case O_D2I:
        a = o_x(o, p->a, 1);
        e_cvt_d2i(j, RDX, a);
        e_cvt_i2d(j, 0, 0, RDX);
        e_ucomi(j, 0, a);
        o_fail(o, p, CC_NE);
        o_fail(o, p, CC_P);
        if (p->imm) {
            uint8_t *at;
            e_alu(j, 0, X_TEST, RDX, RDX);
            at = e_jcc8(j, CC_NE);
            e_movq_rx(j, RAX, a);
            e_alu(j, 1, X_TEST, RAX, RAX);
            o_fail(o, p, CC_S);
            e_here8(j, at);
        }
        o_done(o, v, RDX);
        break;
    case O_TOI32:
        a = o_x(o, p->a, 1);
        e_cvt_d2i64(j, RCX, a);
        o_fail(o, p, CC_O);
        e_mov(j, 0, RCX, RCX);
        o_done(o, v, RCX);
        break;
    case O_FADD: case O_FSUB: case O_FMUL: case O_FDIV: {
        int op = p->op == O_FADD ? XS_ADD : p->op == O_FSUB ? XS_SUB : p->op == O_FMUL ? XS_MUL : XS_DIV;
        d = o_dst(o, v, 0);
        a = o_x(o, p->a, 0);
        b = o->reg[p->b] < 32 ? o->reg[p->b] : -1;
        if (b == d && a != d) {
            if (p->op == O_FADD || p->op == O_FMUL) {
                b = a;
                a = d;
            } else {
                e_movaps(j, 1, b);
                b = 1;
            }
        }
        if (a != d)
            e_movaps(j, d, a);
        if (b < 0)
            e_rm(j, 0xf2, 0, op, d, JR_SP, OSP(p->b));
        else
            e_sd(j, op, d, b);
        o_done(o, v, d);
        break;
    }
    case O_FNEG:
        a = o_x(o, p->a, 1);
        e_fneg(j, 0, a);
        o_done(o, v, 0);
        break;
    case O_FABS:
        a = o_x(o, p->a, 1);
        e_fabs(j, 0, a);
        o_done(o, v, 0);
        break;
    case O_FSQRT:
        a = o_x(o, p->a, 1);
        d = o_dst(o, v, 0);
        e_sd(j, XS_SQRT, d, a);
        o_done(o, v, d);
        break;
    case O_FRND:
        a = o_x(o, p->a, 1);
        d = o_dst(o, v, 0);
        e_round(j, d, a, p->imm);
        o_done(o, v, d);
        break;
    case O_ICMP: case O_FCMP: case O_TRUTH:
        n = o_compare(o, v);
        if (n >= 0)
            e_set(j, n);
        else
            e_set_feq(j, (p->imm & 15) == OC_NE);
        e_set_to(j, RAX);
        o_done(o, v, RAX);
        break;
    case O_BNOT:
        a = o_g(o, p->a, RAX);
        if (a != RAX)
            e_mov(j, 0, RAX, a);
        e_alui(j, 0, X_XOR, RAX, 1);
        o_done(o, v, RAX);
        break;
    case O_GSHAPE:
        a = o_g(o, p->a, RAX);
        e_alumi(j, 0, X_CMP, a, -1, offsetof(JSObject, shape), (int32_t)p->imm);
        o_fail(o, p, CC_NE);
        break;
    case O_GCLASS:
        a = o_g(o, p->a, RAX);
        e_cmp16(j, a, offsetof(JSObject, class_id), (int)p->imm);
        o_fail(o, p, CC_NE);
        break;
    case O_GID:
        a = o_g(o, p->a, RAX);
        e_cmp_id(j, a, (uint32_t)p->imm);
        o_fail(o, p, CC_NE);
        break;
    case O_GEPOCH:
        e_alumi(j, 0, X_CMP, JR_RT, -1, offsetof(JSRuntime, jit_proto_epoch), (int32_t)p->imm);
        o_fail(o, p, CC_NE);
        break;
    case O_GBOUND:
        if (o_imm(o, p->a)) {
            if (o->i[p->a].imm < 0 || o->i[p->a].imm >= 1 << 26) {
                o_site(o, o_exit(o, p->snap, p->fb, p->fbpc), e_jmp(j));
                break;
            }
            b = o_g(o, p->b, RAX);
            e_alui(j, 0, X_CMP, b, (int32_t)o->i[p->a].imm);
            o_fail(o, p, CC_BE);
            break;
        }
        a = o_g(o, p->a, RAX);
        if (o->reg[p->b] >= 32)
            e_cmpm(j, 0, a, JR_SP, OSP(p->b));
        else
            e_alu(j, 0, X_CMP, a, o->reg[p->b]);
        o_fail(o, p, CC_AE);
        break;
    case O_GWIDE:
        a = o_g(o, p->a, RAX);
        e_alu(j, 0, X_TEST, a, a);
        o_fail(o, p, p->imm ? CC_NS : CC_S);
        break;
    case O_LDLEN: case O_LDPTR: case O_LDPROPS: case O_STRH:
        a = o_g(o, p->a, RAX);
        d = o_dst(o, v, RAX);
        e_load(j, p->t == T_PTR, d, a, p->op == O_LDLEN ? offsetof(JSObject, u.array.count) :
               p->op == O_LDPTR ? offsetof(JSObject, u.array.u.values) :
               p->op == O_LDPROPS ? offsetof(JSObject, prop) : 0);
        o_done(o, v, d);
        break;
    case O_STRL:
        a = o_g(o, p->a, RAX);
        d = o_dst(o, v, RAX);
        if (a != d)
            e_mov(j, 0, d, a);
        e_alui(j, 0, X_AND, d, INT32_MAX);
        o_done(o, v, d);
        break;
    case O_NN:
        a = o_g(o, p->a, RAX);
        e_alu(j, 1, X_TEST, a, a);
        o_fail(o, p, CC_E);
        o_done(o, v, a);
        break;
    case O_LDCH:
        a = o_g(o, p->a, RAX);
        b = o_imm(o, p->b) ? -1 : o_g(o, p->b, RCX);
        disp = offsetof(JSString, u) + (b < 0 ? (int32_t)o->i[p->b].imm << p->imm : 0);
        d = o_dst(o, v, RAX);
        o_mem(j, 0, 0, p->imm ? 0x1b7 : 0x1b6, d, a, b, p->imm, disp);
        o_done(o, v, d);
        break;
    case O_VARP:
        d = o_dst(o, v, RAX);
        e_ptr(j, d, (const void *)(intptr_t)p->imm);
        e_load(j, 1, d, d, offsetof(JSVarRef, pvalue));
        o_done(o, v, d);
        break;
    case O_LDV:
        a = o_g(o, p->a, RAX);
        disp = (int32_t)p->imm;
        ix = o_index16(o, p->b, &scale, &disp);
        if (p->t == T_ON) {
            uint8_t *obj;
            o_mem(j, 0, 0, 0x8b, RDX, a, ix, scale, disp + 8);
            o_mem(j, 0, 1, 0x8b, RAX, a, ix, scale, disp);
            e_alui(j, 0, X_CMP, RDX, JS_TAG_OBJECT);
            obj = e_jcc8(j, CC_E);
            e_alui(j, 0, X_CMP, RDX, JS_TAG_NULL);
            o_fail(o, p, CC_NE);
            e_mov32(j, RAX, 0);
            e_here8(j, obj);
            o_done(o, v, RAX);
            break;
        }
        o_mem(j, 0, 0, jt_tag[p->t] == (int8_t)jt_tag[p->t] ? 0x83 : 0x81, 7, a, ix, scale, disp + 8);
        e1(j, jt_tag[p->t]);
        if (p->t == T_F64) {
            uint32_t at = e_jcc(j, CC_NE);
            d = o_dst(o, v, 0);
            o_mem(j, 0xf2, 0, 0x110, d, a, ix, scale, disp);
            o_later(o, v, at, a, ix, pos);
            if (o->nslow)
                o->slow[o->nslow - 1].r = d;
            o_done(o, v, d);
            break;
        }
        o_fail(o, p, CC_NE);
        if (p->t == T_UNDEF || p->t == T_NULL)
            break;
        d = o_dst(o, v, RAX);
        o_mem(j, 0, p->t >= T_OBJ, 0x8b, d, a, ix, scale, disp);
        o_done(o, v, d);
        break;
    case O_LDN: case O_STN: {
        static const struct { uint8_t pfx; uint16_t op; } ops[] = {
            { 0, 0x1b6 }, { 0, 0x1be }, { 0, 0x1b7 }, { 0, 0x1bf }, { 0, 0x8b }, { 0xf3, 0x15a }, { 0xf2, 0x110 },
        };
        const JTyped *t = &jit_typed_tab[p->imm];
        a = o_g(o, p->a, RAX);
        ix = o_imm(o, p->b) ? -1 : o_g(o, p->b, RCX);
        disp = ix < 0 ? (int32_t)o->i[p->b].imm << t->shift : 0;
        scale = t->shift;
        if (p->op == O_LDN) {
            d = o_dst(o, v, t->x ? 0 : RAX);
            o_mem(j, ops[t->kind].pfx, 0, ops[t->kind].op, d, a, ix, scale, disp);
            o_done(o, v, d);
            break;
        }
        if (t->x) {
            d = o_x(o, p->c, 0);
            if (t->kind == E_F32) {
                e_sd(j, 0x15a, 0, d); /* cvtsd2ss */
                d = 0;
            }
            o_mem(j, t->kind == E_F32 ? 0xf3 : 0xf2, 0, 0x111, d, a, ix, scale, disp);
            break;
        }
        d = o_g(o, p->c, RDX);
        if (t->shift == 0) {
            if (d >= RSP && d <= RDI && !((a | (ix < 0 ? 0 : ix)) & 8)) {
                e_mov(j, 0, RDX, d);
                d = RDX;
            }
            o_mem(j, 0, 0, 0x88, d, a, ix, scale, disp);
        } else {
            o_mem(j, t->shift == 1 ? 0x66 : 0, 0, 0x89, d, a, ix, scale, disp);
        }
        break;
    }
    case O_STV: {
        int t = o->i[p->c].t;
        a = o_g(o, p->a, RAX);
        disp = (int32_t)p->imm;
        ix = o_index16(o, p->b, &scale, &disp);
        o_mem(j, 0, 0, 0x83, 7, a, ix, scale, disp + 8);
        e1(j, jt_tag[t]);
        o_later(o, v, e_jcc(j, CC_NE), a, ix, pos);
        if (t == T_F64) {
            d = o_x(o, p->c, 0);
            o_mem(j, 0xf2, 0, 0x111, d, a, ix, scale, disp);
        } else if (o_imm(o, p->c)) {
            o_mem(j, 0, 1, 0xc7, 0, a, ix, scale, disp);
            e4(j, (uint32_t)o->i[p->c].imm);
        } else {
            d = o_g(o, p->c, RDX);
            o_mem(j, 0, 1, 0x89, d, a, ix, scale, disp);
        }
        break;
    }
    case O_STR:
        a = o_g(o, p->a, RAX);
        disp = (int32_t)p->imm;
        ix = o_index16(o, p->b, &scale, &disp);
        o_drop(o, p, a, ix, disp, RDX);
        o_put(o, p->c, a, ix, disp, RDX);
        break;
    case O_PUSH: o_push(o, v, pos); break;
    case O_CALL: o_math(o, v, pos); break;
    default: opt_refuse(o, "no code for it");
    }
}

/* the ways of loads and stores that are not the usual one */
static void o_slow(Opt *o)
{
    Jit *j = o->j;
    int k;
    for (k = 0; k < o->nslow; k++) {
        const OI *p = &o->i[o->slow[k].i];
        int a = o->slow[k].base, ix = o->slow[k].index;
        int32_t disp;
        if (p->op == O_PUSH) {
            /* more room */
            uint32_t g, x;
            int n;
            e_patch(j, o->slow[k].at, j->p - j->buf);
            n = o_save(o, o->slow[k].i, o->slow[k].pos, &g, &x);
            e_mov(j, 1, RDI, RAX);
            e_mov(j, 0, RSI, RCX);
            e_movp(j, RDX, j->ctx);
            e_call(j, (const void *)jl_push_grow);
            o_restore(o, n, g, x);
            e_alu(j, 0, X_TEST, RAX, RAX);
            o_site(o, o_exit(o, p->snap, 0, 0), e_jcc(j, CC_E));
            a = o_g(o, p->a, RAX);
            if (a != RAX)
                e_mov(j, 1, RAX, a);
            e_load(j, 0, RCX, RAX, offsetof(JSObject, u.array.count));
            e_jmp_to(j, o->slow[k].back);
            continue;
        }
        disp = (int32_t)p->imm + (p->b >= 0 && ix < 0 ? (int32_t)o->i[p->b].imm * 16 : 0);
        e_patch(j, o->slow[k].at, j->p - j->buf);
        if (p->op == O_LDV) {
            /* an int as a double */
            o_mem(j, 0, 0, 0x83, 7, a, ix, 3, disp + 8);
            e1(j, JS_TAG_INT);
            o_fail(o, p, CC_NE);
            e_rr(j, 0, 0, 0x157, o->slow[k].r, o->slow[k].r);
            o_mem(j, 0xf2, 0, 0x12a, o->slow[k].r, a, ix, 3, disp);
        } else {
            /* over a value of another type that has no reference */
            uint8_t *at;
            o_mem(j, 0, 0, 0x83, 7, a, ix, 3, disp + 8);
            e1(j, JS_TAG_UNDEFINED);
            at = e_jcc8(j, CC_BE);
            o_mem(j, 0, 0, 0x83, 7, a, ix, 3, disp + 8);
            e1(j, JS_TAG_FLOAT64);
            o_fail(o, p, CC_NE);
            e_here8(j, at);
            o_mem(j, 0, 1, 0xc7, 0, a, ix, 3, disp + 8);
            e4(j, jt_tag[o->i[p->c].t]);
        }
        e_jmp_to(j, o->slow[k].back);
    }
}

/* ---- from block to block ---- */

typedef struct OMove { int d, s; int v; } OMove; /* 0-15 general, 16-31 double, 64 + n on the stack; s -1: the constant v */
static int o_loc(Opt *o, int v)
{
    if (o_imm(o, v) || o->i[v].op == O_KO)
        return -1;
    if (o->reg[v] >= 32)
        return 64 + o->spill[v];
    return o->reg[v] + (o->i[v].t == T_F64 ? 16 : 0);
}
static int o_moves(Opt *o, int from, int to, OMove *m)
{
    int e, k = 0, n = 0, i;
    if (to < 0)
        return 0;
    for (e = 0; e < o->nedge; e++) {
        if (o->edge[e].to != to)
            continue;
        if (o->edge[e].from == from)
            break;
        k++;
    }
    for (i = o->ib[to].first; i >= 0; i = o->i[i].next) {
        int w, d, s;
        if (o->i[i].op != O_PHI || !o->i[i].live)
            continue;
        w = o->pin[o->i[i].a + k];
        d = o_loc(o, i);
        s = o_loc(o, w);
        if (d == s)
            continue;
        m[n].d = d;
        m[n].s = s;
        m[n++].v = w;
    }
    return n;
}
static void o_move1(Opt *o, const OMove *m)
{
    Jit *j = o->j;
    BOOL x = o->i[m->v].t == T_F64;
    if (m->s < 0 && o->i[m->v].op == O_KO) {
        (void)o_g(o, m->v, m->d >= 64 ? RAX : m->d);
        if (m->d >= 64)
            e_store(j, 1, RAX, JR_SP, (m->d - 64) * 8);
    } else if (m->s < 0) {
        if (m->d >= 64)
            e_stim(j, 1, JR_SP, -1, (m->d - 64) * 8, (int32_t)o->i[m->v].imm);
        else
            e_mov32(j, m->d, (uint32_t)o->i[m->v].imm);
    } else if (m->d >= 64 && m->s >= 64) {
        e_load(j, 1, RAX, JR_SP, (m->s - 64) * 8);
        e_store(j, 1, RAX, JR_SP, (m->d - 64) * 8);
    } else if (m->d >= 64) {
        if (x)
            e_movsd_store(j, m->s - 16, JR_SP, -1, (m->d - 64) * 8);
        else
            e_store(j, 1, m->s, JR_SP, (m->d - 64) * 8);
    } else if (m->s >= 64) {
        if (x)
            e_movsd_load(j, m->d - 16, JR_SP, -1, (m->s - 64) * 8);
        else
            e_load(j, 1, m->d, JR_SP, (m->s - 64) * 8);
    } else if (x) {
        e_movaps(j, m->d - 16, m->s - 16);
    } else {
        e_mov(j, 1, m->d, m->s);
    }
}
static void o_move(Opt *o, OMove *m, int n)
{
    int i, k;
    while (n) {
        for (i = 0; i < n; i++) {
            for (k = 0; k < n; k++) {
                if (k != i && m[k].s == m[i].d)
                    break;
            }
            if (k == n)
                break;
        }
        if (i < n) {
            o_move1(o, &m[i]);
            m[i] = m[--n];
            continue;
        }
        /* a cycle: what the first one writes to is saved */
        {
            OMove t = { .s = m[0].d, .v = -1 };
            for (k = 1; k < n && m[k].s != m[0].d; k++)
                ;
            t.v = m[k].v;
            t.d = o->i[t.v].t == T_F64 ? 17 : RCX;
            o_move1(o, &t);
            for (k = 0; k < n; k++) {
                if (m[k].s == t.s)
                    m[k].s = t.d;
            }
        }
    }
}

static int o_next(Opt *o, int b)
{
    for (b++; b < o->nib && !o->ib[b].made; b++)
        ;
    return b;
}
static void o_jump(Opt *o, int from, int to, int next);
/* the compare in the head of a loop that counts, with the limit. Returns the condition to go on. */
static int o_limit(Opt *o, const OLoopB *L)
{
    static const uint8_t icc[] = { CC_L, CC_LE, CC_G, CC_GE, CC_E, CC_NE };
    e_cmpm(OJ, 0, o_g(o, L->x, RAX), JR_SP, L->lim * 8);
    return icc[L->rel];
}
/* before the loop: a limit with which the first compare fails */
static void o_limit0(Opt *o, const OLoopB *L)
{
    if (L->rel == OC_NE) {
        int w = o->pin[o->i[L->iv].a], r = o_g(o, w, RAX);
        e_lea(OJ, 0, RAX, r, L->off);
        e_store(OJ, 0, RAX, JR_SP, L->lim * 8);
    } else {
        e_stim(OJ, 0, JR_SP, -1, L->lim * 8, L->step > 0 ? INT32_MIN : INT32_MAX);
    }
}
/* to the block to, which has code, or out of the loop */
static void o_goto(Opt *o, int from, int to)
{
    OMove m[OPT_SLOTS];
    if (to < 0) {
        o_site(o, o_target(o, to), e_jmp(OJ));
        return;
    }
    o_move(o, m, o_moves(o, from, to, m));
    e_jmp_to(OJ, o->ib[to].addr);
}
/* x is at the limit: the loop is over, or the limit goes on and polls are counted */
static void o_limits(Opt *o)
{
    Jit *j = o->j;
    int l;
    for (l = 0; l < o->nloop && !o->bad; l++) {
        OLoopB *L = &o->loop[l];
        const OIB *B = &o->ib[L->cb];
        OMove m[OPT_SLOTS];
        int cc, x, n, k, charge = RCX;
        BOOL in;
        uint32_t at;
        if (!o->ib[L->hib].made || !L->counted || L->site < 0)
            continue;
        in = B->t >= 0 && opt_in_loop(o, B->t, l);
        o_patch(o, L->site, j->p - j->buf);
        cc = o_compare(o, B->cond);
        at = e_jcc(j, in ? cc : cc ^ 1);
        o_goto(o, L->cb, in ? B->f : B->t);
        e_patch(j, at, j->p - j->buf);
        /* how far it is */
        x = L->step > 0 ? L->n : L->x;
        n = L->step > 0 ? L->x : L->n;
        k = o_g(o, x, RCX);
        if (k != RCX)
            e_mov(j, 0, RCX, k);
        if (o_imm(o, n))
            e_alui(j, 0, X_SUB, RCX, (int32_t)o->i[n].imm);
        else
            e_alu(j, 0, X_SUB, RCX, o_g(o, n, RAX));
        e_mov32(j, RDX, OPT_STRIDE);
        e_alu(j, 0, X_CMP, RCX, RDX);
        e_cmov(j, CC_A, RCX, RDX);
        x = o_g(o, L->x, RAX);
        if (x != RAX)
            e_mov(j, 0, RAX, x);
        e_alu(j, 0, L->step > 0 ? X_ADD : X_SUB, RAX, RCX);
        e_store(j, 0, RAX, JR_SP, L->lim * 8);
        k = 31 - __builtin_clz(L->step < 0 ? -L->step : L->step);
        if (k) {
            e_mov(j, 0, RDX, RCX);
            e_shift(j, X_SHR, RDX, k);
            charge = RDX;
        }
        o_mem(j, 0, 0, 0x29, charge, JR_RT, -1, 0, offsetof(JSRuntime, poll_left));
        /* the way out is the state at the head */
        in = in ? B->t : B->f;
        n = o_moves(o, L->cb, in, m);
        if (in == L->hib) {
            o_move(o, m, n);
            n = 0;
        }
        e_alumi(j, 0, X_CMP, JR_RT, -1, offsetof(JSRuntime, poll_left), 0);
        o_site(o, o_exit(o, L->hsnap, 0, 0), e_jcc(j, CC_S));
        o_move(o, m, n);
        e_jmp_to(j, o->ib[in].addr);
    }
}
/* the end of the block b. next: the one that the code goes on with, or -1. */
static void o_end(Opt *o, int b, int next, int as)
{
    const OIB *B = &o->ib[b];
    OMove m[OPT_SLOTS];
    int nt, nf;
    int l;
    (void)as;
    for (l = 0; l < o->nloop; l++) {
        if (o->loop[l].counted && o->loop[l].pib == b)
            o_limit0(o, &o->loop[l]);
    }
    if (B->loop >= 0 && o->loop[B->loop].counted && o->loop[B->loop].cb == b) {
        OLoopB *L = &o->loop[B->loop];
        int in = B->t >= 0 && opt_in_loop(o, B->t, B->loop) ? B->t : B->f, cc = o_limit(o, L);
        if (in == L->hib && !o_moves(o, b, in, m)) {
            e_patch(OJ, e_jcc(OJ, cc), o->ib[in].addr);
            o_site(o, &L->site, e_jmp(OJ));
            return;
        }
        o_site(o, &L->site, e_jcc(OJ, cc ^ 1));
        o_jump(o, b, in, next);
        return;
    }
    if (B->cond < 0) {
        o_jump(o, b, B->t, next);
        return;
    }
    nt = o_moves(o, b, B->t, m);
    nf = o_moves(o, b, B->f, m);
#define BACK(t) ((t) >= 0 && (t) <= b)
    if (!nt && !BACK(B->t) && !(B->t == next && !nf && !BACK(B->f))) {
        o_branch(o, B->cond, TRUE, o_target(o, B->t));
        o_jump(o, b, B->f, next);
    } else if (!nf && !BACK(B->f)) {
        o_branch(o, B->cond, FALSE, o_target(o, B->f));
        o_jump(o, b, B->t, next);
    } else {
        /* the way for true from here on after the other one */
        int list = -1;
        o_branch(o, B->cond, TRUE, &list);
        o_jump(o, b, B->f, -1);
        o_patch(o, list, OJ->p - OJ->buf);
        o_jump(o, b, B->t, next);
    }
#undef BACK
}
static void o_block(Opt *o, int b)
{
    int i, pos = o->ib[b].start;
    for (i = o->ib[b].first; i >= 0 && !o->bad; i = o->i[i].next) {
        if (!o->i[i].live || o->i[i].op == O_PHI || o->i[i].fused)
            continue;
        pos += 2;
        o_ins(o, i, pos);
        if (OJ->end - OJ->p < 8192)
            opt_refuse(o, "no room");
    }
}
static void o_jump(Opt *o, int from, int to, int next)
{
    OMove m[OPT_SLOTS];
    int n;
    if (to < 0) {
        o_site(o, o_target(o, to), e_jmp(OJ));
        return;
    }
    n = o_moves(o, from, to, m);
    o_move(o, m, n);
    if (to <= from) {
        /* a round of the loop: the interrupt, and then its head once more when it is short */
        const OIB *T = &o->ib[to];
        int i, k = 0;
        OLoopB *L = &o->loop[T->loop];
        if (!L->counted) {
            e_decm(OJ, JR_RT, offsetof(JSRuntime, poll_left));
            o_site(o, o_exit(o, L->hsnap, 0, 0), e_jcc(OJ, CC_S));
        }
        for (i = T->first; i >= 0; i = o->i[i].next)
            k += o->i[i].live && o->i[i].op != O_PHI && !o->i[i].fused;
        if (L->counted == 1) {
            /* the compare was before */
        } else if (k <= 8 && L->counted) {
            int in = T->t >= 0 && opt_in_loop(o, T->t, T->loop) ? T->t : T->f;
            if (in > to && o->ib[in].addr && !o_moves(o, to, in, m)) {
                o_block(o, to);
                e_patch(OJ, e_jcc(OJ, o_limit(o, L)), o->ib[in].addr);
                o_site(o, &L->site, e_jmp(OJ));
                return;
            }
        } else if (k <= 8 && T->cond >= 0 && !(T->t >= 0 && T->t <= to) && !(T->f >= 0 && T->f <= to)) {
            OMove u[OPT_SLOTS];
            int in = T->f, nt = o_moves(o, to, T->t, u), nf = o_moves(o, to, T->f, u);
            BOOL sense = FALSE;
            /* straight to the block in the loop, and the way out is not taken */
            if (in < 0 || !opt_in_loop(o, in, T->loop)) {
                in = T->t;
                sense = TRUE;
            }
            if (!nt && !nf && in >= 0 && o->ib[in].addr) {
                int list = -1;
                o_block(o, to);
                o_branch(o, T->cond, sense, &list);
                o_patch(o, list, o->ib[in].addr);
                in = sense ? T->f : T->t;
                if (in >= 0 && o->ib[in].addr)
                    e_jmp_to(OJ, o->ib[in].addr);
                else
                    o_site(o, o_target(o, in), e_jmp(OJ));
                return;
            }
        }
        e_jmp_to(OJ, T->addr);
        return;
    }
    if (to != next)
        o_site(o, &o->ib[to].site, e_jmp(OJ));
}

/* a reference for the value v */
static void o_incref(Opt *o, int v)
{
    int r = o_g(o, v, RAX);
    uint8_t *null = NULL;
    if (o->i[v].t == T_ON) {
        e_alu(OJ, 1, X_TEST, r, r);
        null = e_jcc8(OJ, CC_E);
    }
    jit_incref(OJ, r);
    if (null)
        e_here8(OJ, null);
}

/* ---- the ways out ---- */

static void o_stub(Opt *o, int snap, uint32_t pc, int fb, uint32_t fbpc, OLoop *l)
{
    Jit *j = o->j;
    JStub *s;
    if (j->nstub == j->cstub) {
        jit_give_up(j);
        return;
    }
    s = &j->stubs[j->nstub];
    memset(s, 0, sizeof(*s));
    s->f = j->f;
    {
        size_t n = j->nscratch;
        s->s = jit_keep(j, jit_snap(j, TRUE));
        j->nscratch = n;
        j->kept = NULL;
    }
    s->pc = pc - opt_fr(o, pc)->pc;
    s->at = j->p - j->buf;
    s->kind = S_NEXT;
    s->inside = snap >= 0 && o->snap[snap].inside == 1;
    s->site = jit_alloc(j, 8);
    if (fb) {
        OExit *x = jit_alloc(j, sizeof(*x));
        if (j->failed)
            return;
        x->l = l;
        x->rf = opt_fr(o, fbpc)->f->rf;
        x->pc = fbpc - opt_fr(o, fbpc)->pc;
        x->fb = fb;
        x->start = pc == o->h;
        s->opt = x;
    }
    e_mov32(j, JR_Y, j->nstub++);
    e_jmp_to(j, j->t_stub);
}

/* the number v for a way out, in the double register x: it is made again when the int is not exact. at: free slots of
   the stack. */
static void o_exact(Opt *o, int v, int x, int at)
{
    static const uint16_t sd[] = { [O_ADD] = XS_ADD, [O_SUB] = XS_SUB, [O_MUL] = XS_MUL };
    Jit *j = o->j;
    const OI *p = &o->i[v];
    if (!(p->flag & OI_LOOSE)) {
        e_cvt_i2d(j, 0, x, o_g(o, v, RCX));
        return;
    }
    if (o->i[p->b].flag & OI_LOOSE) {
        o_exact(o, p->b, 0, at);
        if (o->i[p->a].flag & OI_LOOSE) {
            e_movsd_store(j, 0, JR_SP, -1, at * 8);
            o_exact(o, p->a, 0, at + 1);
            e_movsd_load(j, 1, JR_SP, -1, at * 8);
        } else {
            e_movaps(j, 1, 0);
            o_exact(o, p->a, 0, at);
        }
    } else {
        o_exact(o, p->a, 0, at);
        o_exact(o, p->b, 1, at);
    }
    e_sd(j, sd[p->op], 0, 1);
}
/* the values that a way out reads for v: their registers */
static uint32_t o_exact_regs(Opt *o, int v)
{
    const OI *p = &o->i[v];
    if (p->flag & OI_LOOSE)
        return o_exact_regs(o, p->a) | o_exact_regs(o, p->b);
    return o->reg[v] >= 0 && o->reg[v] < 32 && p->op != O_KI ? 1u << o->reg[v] : 0;
}
static void o_out(Opt *o, int x, int stack, OLoop *l, BOOL last)
{
    Jit *j = o->j;
    const OSnap *s = &o->snap[o->ex[x].snap];
    uint32_t g = 0, xg;
    BOOL frees = FALSE;
    int k, nf = 0, lo = o->f->lo;
    const OFrame *fr, *in[OPT_FRAMES];
    jit_func(j, o->f);
    j->func = o->func;
    o_patch(o, o->ex[x].site, j->p - j->buf);
    if (o->ex[x].undo) {
        int d = o->ex[x].ua, ub = o->ex[x].ub, op = o->ex[x].undo == O_ADD ? X_SUB : X_ADD;
        if (o_imm(o, ub))
            e_alui(j, 0, op, d, (int32_t)o->i[ub].imm);
        else
            e_alu(j, 0, op, d, o_g(o, ub, RCX));
    }
    jit_state(j, l->v.s);
    jit_no_facts(j);
    jit_set_epoch(j, FALSE);
    j->pin = j->xpin = 0;
    for (k = 0; k < s->n; k++) {
        int v = o->se[s->start + k].v, i = j->lo + o->se[s->start + k].slot;
        frees |= o->se[s->start + k].old && jit_owns(j, i);
        if (v >= 0 && (o->i[v].flag & OI_LOOSE))
            g |= o_exact_regs(o, v);
        else if (v >= 0 && o->reg[v] >= 0 && o->reg[v] < 32) {
            if (o->i[v].t == T_F64)
                j->xpin |= 1u << o->reg[v];
            else
                g |= 1u << o->reg[v];
        }
        frees |= !IS_TEMP(i) && T_IS_REF(j->v[i].type) && !(j->v[i].flags & JF_HELD);
    }
    j->pin = g;
    xg = j->xpin;
    if (frees) {
        /* something can be freed here: each object that gets a slot has its reference before */
        for (k = 0; k < s->n; k++) {
            int v = o->se[s->start + k].v;
            if (v >= 0 && o->i[v].t >= T_OBJ)
                o_incref(o, v);
        }
    }
    for (k = 0; k < s->n; k++) {
        if (o->se[s->start + k].old)
            jit_consume(j, j->lo + o->se[s->start + k].slot);
    }
    for (fr = opt_fr(o, s->pc); fr->up >= 0; fr = &o->fr[fr->up])
        in[nf++] = fr;
    for (k = 0; k < s->n || nf; k++) {
        int v, i, r, t;
        JV w = { .kind = K_IMM };
        uint16_t *map;
        while (nf && (k == s->n || o->se[s->start + k].slot >= in[nf - 1]->win)) {
            /* into the function that is called here, with no values for now */
            fr = in[--nf];
            for (i = fr->win; i <= fr->lo + fr->argc; i++) {
                j->v[lo + i] = (JV){ .type = T_UNDEF, .kind = K_IMM, .flags = JF_DIRTY };
                j->hinted[lo + i] = 0;
            }
            j->change++;
            jit_push(j, fr->f, fr->argc, fr->func, TRUE, fr->this ? lo + fr->win : -1, FALSE);
            j->pin = g;
            j->xpin = xg;
        }
        if (k == s->n)
            break;
        v = o->se[s->start + k].v;
        i = lo + o->se[s->start + k].slot;
        if (v < 0)
            continue;
        r = o->reg[v];
        w.type = t = o->i[v].t;
        map = t == T_F64 ? j->xmap : j->gmap;
        if (o->i[v].op == O_KI) {
            w.x = (uint32_t)o->i[v].imm;
            jit_assign(j, i, w, NULL);
            continue;
        }
        if (t == T_UNDEF || t == T_NULL) {
            jit_assign(j, i, w, NULL);
            continue;
        }
        if (o->i[v].flag & OI_LOOSE) {
            w.type = T_NULL;
            jit_assign(j, i, w, NULL);
            o_exact(o, v, 0, o->nspill - o->nloose);
            e_movsd_store(j, 0, JR_F, -1, HOME(i));
            e_stim(j, 1, JR_F, -1, HOME(i) + 8, jt_tag[T_F64]);
            j->v[i] = (JV){ .type = T_F64 };
            j->change++;
            continue;
        }
        if (r >= 0 && r < 32 && !map[r] && t != T_ON) {
            w.kind = K_REG;
            w.reg = r;
            w.flags = t >= T_OBJ && !frees ? JF_OWED : 0;
            jit_assign(j, i, w, NULL);
            continue;
        }
        /* to its slot */
        w.type = T_NULL;
        jit_assign(j, i, w, NULL);
        if (t == T_F64) {
            e_movsd_store(j, o_x(o, v, 0), JR_F, -1, HOME(i));
        } else {
            r = o_g(o, v, RAX);
            if (t >= T_OBJ && !frees)
                o_incref(o, v);
            e_store(j, 1, r, JR_F, HOME(i));
        }
        if (t == T_ON) {
            uint8_t *obj;
            e_stim(j, 1, JR_F, -1, HOME(i) + 8, JS_TAG_OBJECT);
            e_alu(j, 1, X_TEST, r, r);
            obj = e_jcc8(j, CC_NE);
            e_stim(j, 1, JR_F, -1, HOME(i) + 8, JS_TAG_NULL);
            e_here8(j, obj);
            t = T_UNK;
        } else {
            e_stim(j, 1, JR_F, -1, HOME(i) + 8, jt_tag[t]);
        }
        j->v[i] = (JV){ .type = t };
        j->change++;
    }
    if (stack)
        e_alui(j, 1, X_ADD, JR_SP, stack);
    if (s->poll) {
        jit_flush(j);
        jit_unlend(j);
        jit_exit(j, s->pc - opt_fr(o, s->pc)->pc, JIT_POLL);
        return;
    }
    if (o->ex[x].fb && last) {
        /* no other try: how often */
        int32_t disp;
        int b;
        uint32_t at;
        b = e_at(j, &l->budget, &disp);
        e_decm(j, b, disp);
        at = e_jcc(j, CC_NS);
        o_stub(o, o->ex[x].snap, s->pc, FB_GIVE_UP, o->ex[x].fbpc, l);
        e_patch(j, at, j->p - j->buf);
        o_stub(o, o->ex[x].snap, s->pc, 0, 0, l);
        return;
    }
    o_stub(o, o->ex[x].snap, s->pc, o->ex[x].fb, o->ex[x].fbpc, l);
}

/* The machine code. Everything is in the frame at its start, and the types are those of o->etype. */
static BOOL opt_code(Opt *o, OInfo *info)
{
    Jit *j = o->j;
    OLoop *l;
    uint8_t *start, *hot, *hot_end;
    int i, b, stack = (o->nspill * 8 + 15) & ~15, ncold;
    uint32_t stubs = j->nstub;
    for (i = 0; i < o->ns; i++) {
        int k = j->lo + i, x;
        if (!o->need[i])
            continue;
        if (j->v[k].kind == K_ALIAS) {
            if (IS_TEMP(k))
                jit_own_copy(j, k, TRUE);
            else
                jit_lend(j, k);
        }
        if (o->etype[i] == T_INT && o->wide[0][i]) {
            j->pin = j->xpin = 0;
            x = jit_x(j, k);
            jit_assign(j, k, (JV){ .type = T_F64, .kind = K_REG, .reg = x }, NULL);
        }
    }
    j->pin = j->xpin = 0;
    jit_flush1(j);
    jit_noregs(j);
    start = j->p;
    ncold = j->ncold;
    l = jit_alloc(j, sizeof(*l));
    if (j->failed)
        return FALSE;
    memset(l, 0, sizeof(*l));
    l->info = info;
    l->budget = 2000;
    l->v.f = j->f;
    l->v.pc = o->h;
    l->v.addr = j->p - j->buf;
    l->v.s = jit_snap(j, FALSE);
    o->l = l;
    o->nex = o->nsite = o->nslow = o->ntramp = 0;
    /* what opt_failed writes over */
    e1(j, 0x0f);
    e4(j, 0x0000441f);
    if (stack)
        e_alui(j, 1, X_SUB, JR_SP, stack);
    if (o->room) {
        /* for the frames of the functions that it calls */
        e_lea(j, 1, JR_Y, JR_F, HOME(j->lo + o->room - 1) + JIT_INLINE_SLOTS * 16);
        e_cmpm(j, 1, JR_Y, JR_RT, offsetof(JSRuntime, rv_end));
        o_site(o, o_exit(o, o->loop[0].psnap, FB_GIVE_UP, o->h), e_jcc(j, CC_A));
    }
    for (b = 0; b < o->nib && !o->bad; b++) {
        int next;
        if (!o->ib[b].made)
            continue;
        o->ib[b].addr = j->p - j->buf;
        o_patch(o, o->ib[b].site, o->ib[b].addr);
        o->ib[b].site = -1;
        o_block(o, b);
        next = o_next(o, b);
        if (!o->bad)
            o_end(o, b, next, b);
    }
    if (o->bad || j->failed || o->nex + 2 > j->cstub - (int)j->nstub - JIT_COLD / 2) {
        opt_refuse(o, "stubs");
        goto refused;
    }
    hot = j->p;
    hot_end = j->end;
    j->p = j->cold_p;
    j->end = j->cold_end;
    o->cold = j->p - j->buf;
    o_slow(o);
    o_limits(o);
    j->kept = j->kept_full = NULL;
    for (i = 0; i < o->nex && !o->bad && !j->failed; i++) {
        if (j->end - j->p < JIT_ROOM_OP || j->ncold > JIT_COLD - 100) {
            opt_refuse(o, "no room");
            break;
        }
        o_out(o, i, stack, l, info->tries >= OPT_TRIES);
    }
    jit_func(j, o->f);
    j->func = o->func;
    jit_state(j, l->v.s);
    l->again = j->p - j->buf;
    o_stub(o, -1, o->h, 0, 0, l);
    if (o->bad) {
        j->p = hot;
        j->end = hot_end;
        goto refused;
    }
    j->cold_p = j->p;
    j->p = hot;
    j->end = hot_end;
    j->kept = j->kept_full = NULL;
    l->next = info->loops;
    info->loops = l;
    j->onew = l;
    return !j->failed;
 refused:
    jit_state(j, l->v.s);
    j->p = start;
    j->ncold = ncold;
    j->nstub = stubs;
    return FALSE;
}
#undef OJ

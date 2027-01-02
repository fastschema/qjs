/* What the JIT knows of fields that were read or written. Included by regvm-jit.h.

   Methods that are a part of the code of their caller read the same fields of the same objects again and again.
   A fact says: the field at of the object with the number c has the value v, whose type, shape and register are
   known. A value gets a number (JV.n) when a fact is made for it or for a field of it. Two slots with the same
   number have the same value, and a number is never used again. Variables of the global object and of closures
   that stay where they are have facts too, with the number FACT_VAR and their address.

   Facts end when something can write to the field: a store into a field at the same place of an object that can
   be the same one, and every instruction that is not in jit_keeps_facts. At labels there are none. They are in the
   states of stubs, as slots behind all others: first the key (n: c, x: the place), and then the value, which is
   K_MEM when it is only in the heap. A fact of an object that no slot and no other fact has is of no use.

   A register can belong to a slot and to a fact (Jit.fmap). The one of a fact can be taken at any time.

   A value without a reference of its own (JF_OWED) is safe as long as a fact says that the field of an object
   still has it, and that object is safe or a slot has a reference of it. So it gets no reference when another
   value is given back (jit_settle_but): what is freed then can not be what a slot still reaches. */

#define FACT_VAR 1 /* the number of no value */
/* the place for the address of the properties of an object, as a value of the type T_INT with 64 bits. It changes
   only with a new key, and is not in the heap as a value: this fact is one as long as it has a register. */
#define FACT_PROPS 0xffffffffu
#define FACT_KEY(k) (JIT_ALL + 2 * (k))
#define FACT_VAL(k) (JIT_ALL + 2 * (k) + 1)
#define IS_FACT(i) ((i) >= JIT_ALL)

/* the shape of an object, 0 when it is not known */
static uint32_t jit_x_of(const JV *v) { return v->type == T_OBJ && !(v->flags & JF_FUN) ? v->x : 0; }

static uint16_t *jit_fmap(Jit *j, const JV *v) { return j->fmap[v->type == T_F64]; }

/* the fact k has its value in the heap only */
static void jit_fact_unreg(Jit *j, int k)
{
    JV *v = &j->v[FACT_VAL(k)];
    if (v->kind == K_REG) {
        jit_fmap(j, v)[v->reg] = 0;
        v->kind = K_MEM;
        v->reg = 0;
        j->change++;
        if (j->v[FACT_KEY(k)].x == FACT_PROPS)
            memset(&j->v[FACT_KEY(k)], 0, 2 * sizeof(JV));
    }
}
/* no fact has the register r, a double register with x */
static void jit_reg_taken(Jit *j, int x, int r)
{
    if (j->fmap[x][r])
        jit_fact_unreg(j, j->fmap[x][r] - 1);
}
static void jit_fact_gone(Jit *j, int k)
{
    jit_fact_unreg(j, k);
    memset(&j->v[FACT_KEY(k)], 0, 2 * sizeof(JV));
    j->fhinted[k] = 0;
    j->change++;
}
static void jit_no_facts(Jit *j)
{
    int k;
    for (k = 0; k < JFACTS && !j->v[FACT_KEY(k)].n; k++)
        ;
    if (k == JFACTS)
        return;
    memset(&j->v[JIT_ALL], 0, 2 * JFACTS * sizeof(JV));
    memset(j->fmap, 0, sizeof(j->fmap));
    memset(j->fhinted, 0, sizeof(j->fhinted));
    j->change++;
}
static void jit_set_epoch(Jit *j, BOOL ok)
{
    if (j->v[FACT_EPOCH].type != ok) {
        j->v[FACT_EPOCH].type = ok;
        j->change++;
    }
}

/* a number that no value has, and that is not FACT_VAR */
static uint32_t jit_next_number(Jit *j)
{
    j->numbers = j->numbers < FACT_VAR ? FACT_VAR + 1 : j->numbers + 1;
    return j->numbers;
}
/* the number of the value in slot i */
static uint32_t jit_number(Jit *j, int i)
{
    JV *v = &j->v[jroot(j, i)];
    if (!j->facts)
        return jit_next_number(j);
    if (!v->n) {
        v->n = jit_next_number(j);
        j->change++;
    }
    return v->n;
}

/* the fact for the field at of c, or -1 */
static int jit_fact(Jit *j, uint32_t c, uint32_t at)
{
    int k;
    for (k = 0; k < JFACTS; k++) {
        if (j->v[FACT_KEY(k)].n == c && j->v[FACT_KEY(k)].x == at)
            return k;
    }
    return -1;
}

/* whether a slot but the slot no has a reference of the value n, or keeps it in another way */
static BOOL jit_kept(Jit *j, uint32_t n, int no, int depth)
{
    int i;
    if (n == FACT_VAR)
        return TRUE;
    for (i = 0; jit_each(j, &i); i++) {
        const JV *v = &j->v[i];
        if (v->n == n && i != no && v->kind != K_ALIAS && !(v->flags & JF_OWED))
            return TRUE;
    }
    for (i = 0; i < JFACTS && depth < 5; i++) {
        if (j->v[FACT_VAL(i)].n == n && jit_kept(j, j->v[FACT_KEY(i)].n, no, depth + 1))
            return TRUE;
    }
    return FALSE;
}

/* The shape of the object with the number n, or 0 */
static uint32_t jit_shape_of(Jit *j, uint32_t n)
{
    int i;
    for (i = 0; jit_each(j, &i); i++) {
        if (j->v[i].n == n && jit_x_of(&j->v[i]))
            return j->v[i].x;
    }
    for (i = 0; i < JFACTS; i++) {
        if (j->v[FACT_VAL(i)].n == n && jit_x_of(&j->v[FACT_VAL(i)]))
            return j->v[FACT_VAL(i)].x;
    }
    return 0;
}

/* facts of objects that nothing has any more are gone */
static void jit_old_facts(Jit *j)
{
    uint32_t used = 0;
    int i, k, n = 0;
    for (k = 0; k < JFACTS; k++)
        n += j->v[FACT_KEY(k)].n > FACT_VAR;
    if (!n)
        return;
    for (i = 0; i < JIT_ALL_SLOTS; i++) {
        uint32_t c;
        if (i < JIT_ALL && !jit_each(j, &i))
            i = JIT_ALL;
        c = j->v[i].n;
        if (!c || (IS_FACT(i) && !((i - JIT_ALL) & 1)))
            continue;
        for (k = 0; k < JFACTS; k++)
            used |= (uint32_t)(j->v[FACT_KEY(k)].n == c) << k;
    }
    for (k = 0; k < JFACTS; k++) {
        if (j->v[FACT_KEY(k)].n > FACT_VAR && !(used >> k & 1))
            jit_fact_gone(j, k);
    }
}

/* A new fact: the field at of c has the value v, in no register, a constant or in the register v.reg. h: what it
   is now, or NULL. */
static void jit_learn(Jit *j, uint32_t c, uint32_t at, JV v, const JSValue *h)
{
    int k = jit_fact(j, c, at), i;
    if (!j->facts)
        return;
    if (v.type == T_UNK) {
        if (k >= 0)
            jit_fact_gone(j, k);
        return;
    }
    for (i = 0; i < JFACTS && k < 0; i++) {
        if (!j->v[FACT_KEY(i)].n)
            k = i;
    }
    for (i = 0; i < JFACTS && k < 0; i++) {
        /* of an object that nothing has any more */
        if (!jit_kept(j, j->v[FACT_KEY(i)].n, -1, 0))
            k = i;
    }
    if (k < 0) {
        k = j->fact_next;
        j->fact_next = (k + 1) % JFACTS;
    }
    jit_fact_gone(j, k);
    v.flags &= JF_ARR;
    if (v.type != T_OBJ && v.kind != K_IMM)
        v.x = 0;
    if (v.kind != K_REG)
        v.reg = 0;
    j->v[FACT_KEY(k)] = (JV){ .n = c, .x = at };
    j->v[FACT_VAL(k)] = v;
    if (v.kind == K_REG) {
        jit_reg_taken(j, v.type == T_F64, v.reg);
        jit_fmap(j, &v)[v.reg] = k + 1;
    }
    if (h) {
        j->fhint[k] = *h;
        j->fhinted[k] = 1;
    }
    j->change++;
}

/* before a store into the field at of c, whose shape is sh, or into a variable */
static void jit_facts_written(Jit *j, uint32_t c, uint32_t at, uint32_t sh)
{
    int k;
    for (k = 0; k < JFACTS; k++) {
        const JV *key = &j->v[FACT_KEY(k)];
        uint32_t x;
        if (!key->n || (key->n == FACT_VAR) != (c == FACT_VAR) || (key->x != at && (c != FACT_VAR || at)))
            continue;
        if (key->n == c || !sh || !(x = jit_shape_of(j, key->n)) || x == sh)
            jit_fact_gone(j, k);
    }
}

/* The object in slot o has changed its shape from sh to sh1: what was known of others can be about it. */
static void jit_facts_shape(Jit *j, int o, uint32_t sh, uint32_t sh1)
{
    uint32_t n = j->v[jroot(j, o)].n;
    int k;
    for (k = 0; k < JFACTS; k++) {
        JV *key = &j->v[FACT_KEY(k)], *v = &j->v[FACT_VAL(k)];
        uint32_t x;
        if (!key->n)
            continue;
        /* the properties can have moved */
        if (key->x == FACT_PROPS && key->n != FACT_VAR &&
            (!n || key->n == n || !(x = jit_shape_of(j, key->n)) || x == sh || x == sh1)) {
            jit_fact_gone(j, k);
            continue;
        }
        if (v->type == T_OBJ && n && v->n == n)
            v->x = sh1;
        else if (v->type == T_OBJ && v->x == sh)
            v->x = 0;
    }
    j->change++;
}

/* what was found out of the value in slot i is so for the fact with it too */
static void jit_found_out(Jit *j, int i)
{
    const JV *v = &j->v[i];
    int k;
    if (!v->n || v->type != T_OBJ)
        return;
    for (k = 0; k < JFACTS; k++) {
        JV *w = &j->v[FACT_VAL(k)];
        if (w->n == v->n && w->type == T_OBJ) {
            if (!(v->flags & JF_FUN) && v->x)
                w->x = v->x;
            w->flags |= v->flags & JF_ARR;
        }
    }
}

/* whether the facts stay over an instruction, or it says itself what it changes. All others do not run
   with facts: what they write to is not looked at. */
static BOOL jit_keeps_facts(int op)
{
    switch (op) {
    case RV_MOV: case RV_MOVL: case RV_SETL: case RV_MOVT: case RV_LOADK: case RV_LOADKL: case RV_LOADKR:
    case RV_LOADKRL: case RV_MOVW: case RV_SETLW: case RV_LOADKW: case RV_TMOV: case RV_GETLC: case RV_GETLCT:
    case RV_ADD: case RV_ADDL: case RV_ADDK: case RV_ADDKL: case RV_SUB: case RV_SUBL: case RV_SUBK:
    case RV_SUBKL: case RV_KADD: case RV_KSUB: case RV_MUL ... RV_SHRK: case RV_KSHL: case RV_POW: case RV_POWK:
    case RV_NOT ... RV_POSTDEC: case RV_ADDLOC: case RV_ADDLOCK:
    case RV_GETF: case RV_GETFL: case RV_GETFT: case RV_PUTF:
    case RV_GETVR: case RV_GETVRL: case RV_GETVAR: case RV_GETVARU:
    case RV_PUTVAR: case RV_PUTVARI: case RV_PUTVR: case RV_SETVR: case RV_SETVRK:
    case RV_GETEL: case RV_GETELT: case RV_GETELK: case RV_GETELKT: case RV_GETEL3: case RV_PUTEL:
    case RV_JF: case RV_JT: case RV_JFN: case RV_JTN: case RV_JFND: case RV_JTND: case RV_LNOT:
    case RV_GOTO: case RV_JMPW: case RV_POLL: case RV_LT ... RV_SNEK: case RV_JLTF ... RV_JSEQKT:
    case RV_JISF: case RV_JIST: case RV_ISX: case RV_JTYPEF: case RV_JTYPET: case RV_TYPEIS:
    case RV_CALL: case RV_CALLM: case RV_CALLML: case RV_CALLD: case RV_CALLMD: case RV_CALLMLD:
    case RV_CALLS: case RV_CALLSD: case RV_NEW: case RV_CRES: case RV_FREE: case RV_THISC: case RV_INSTOF:
    case RV_OBJ: case RV_W_OBJECT_LIT: case RV_W_ARRAY_FROM: /* they write to a new object */
    case RV_RET: case RV_RETL: case RV_RETK: case RV_RETU: case RV_RETN ... RV_OP_COUNT - 1:
        return TRUE;
    }
    return FALSE;
}

#ifdef JIT_FACT_CHECK
/* code that stops the program when a fact is wrong */
static void jit_check_facts(Jit *j)
{
    int k, i;
    for (k = 0; k < JFACTS; k++) {
        const JV *key = &j->v[FACT_KEY(k)], *v = &j->v[FACT_VAL(k)];
        uint32_t x;
        uint8_t *at;
        if (!key->n)
            continue;
        if (key->n == FACT_VAR) {
            e_ptr(j, JR_X, (void *)((uintptr_t)j->rt >> 32 << 32 | key->x));
        } else {
            for (i = 0; i < j->total && (j->v[i].n != key->n || j->v[i].kind == K_ALIAS); i++)
                ;
            if (i == j->total)
                continue;
            if (j->v[i].kind == K_REG)
                e_mov(j, 1, JR_X, j->v[i].reg);
            else if (j->v[i].flags & JF_DIRTY)
                continue;
            else
                e_load(j, 1, JR_X, JR_F, HOME(i));
            if ((x = jit_shape_of(j, key->n)) != 0) {
                e_alumi(j, 0, X_CMP, JR_X, -1, offsetof(JSObject, shape), x);
                at = e_jcc8(j, CC_E);
                e_trap(j);
                e_here8(j, at);
            }
            if (key->x == FACT_PROPS) {
                e_cmpm(j, 1, v->reg, JR_X, offsetof(JSObject, prop));
                at = e_jcc8(j, CC_E);
                e_trap(j);
                e_here8(j, at);
                continue;
            }
            e_load(j, 1, JR_X, JR_X, offsetof(JSObject, prop));
            e_alui(j, 1, X_ADD, JR_X, key->x * 16);
        }
        e_alumi(j, 0, X_CMP, JR_X, -1, 8, jt_tag[v->type]);
        at = e_jcc8(j, CC_E);
        e_trap(j);
        e_here8(j, at);
        if (v->type == T_NULL || v->type == T_UNDEF)
            continue;
        if (v->type == T_OBJ && v->x) {
            e_load(j, 1, JR_Y, JR_X, 0);
            e_alumi(j, 0, X_CMP, JR_Y, -1, offsetof(JSObject, shape), v->x);
            at = e_jcc8(j, CC_E);
            e_trap(j);
            e_here8(j, at);
        }
        if (v->kind == K_MEM || (v->kind == K_IMM && v->type == T_F64))
            continue;
        if (v->kind == K_IMM) {
            e_alumi(j, 0, X_CMP, JR_X, -1, 0, v->x);
        } else if (v->type == T_F64) {
            e_movq_rx(j, JR_Y, v->reg);
            e_cmpm(j, 1, JR_Y, JR_X, 0);
        } else {
            e_cmpm(j, v->type >= T_OBJ, v->reg, JR_X, 0);
        }
        at = e_jcc8(j, CC_E);
        e_trap(j);
        e_here8(j, at);
    }
}
#endif

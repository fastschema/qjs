/* Objects and arrays with a spread in machine code: { ...o, x } and [...a, x]. Included by regvm-jit-ops.h.

   An object starts with a block that has room for the shape it ends with (jit_last_shape), so the keys that a
   spread and the fields after it add need no other block. */

/* The shape that the object of the literal before end, with the shape sh now, has after the spreads and the fields
   that follow, as far as the sites of the spreads have seen them. Only the room depends on it. */
static JSShape *jit_last_shape(Jit *j, uint32_t end, JSShape *sh)
{
    const RVFunc *rf = j->f->rf;
    const JSFunctionBytecode *b = rf->b;
    const RVPcMask *m = rv_pc_find(rf, end);
    const uint8_t *bc = b->byte_code_buf, *p, *e = bc + b->byte_code_len;
    int depth = 1, n, site = 0;
    if (!m || m->old < 0 || (bc[m->old] != OP_object && bc[m->old] != OP_object_lit))
        return sh;
    for (p = bc; p < bc + m->old; p += short_opcode_info(p[0]).size)
        site += p[0] == OP_copy_rest || (p[0] == OP_copy_data_properties && p[1] == (2 | 1 << 2));
    for (p += short_opcode_info(p[0]).size, n = 0; p < e && n < 300; p += short_opcode_info(p[0]).size, n++) {
        const JSOpCode *info = &short_opcode_info(p[0]);
        int pop = info->n_pop, i;
        switch (info->fmt) {
        case OP_FMT_npop: case OP_FMT_npop_u16:
            pop += get_u16(p + 1);
            break;
        case OP_FMT_npopx:
            pop += p[0] - OP_call0;
            break;
        }
        switch (p[0]) {
        case OP_goto: case OP_goto8: case OP_goto16:
            /* the other side of a condition starts without the value of this one */
            pop = 1;
            break;
        case OP_define_field:
            if (depth == 2 && !__JS_AtomIsTaggedInt(get_u32(p + 1)) && !jit_has(sh, get_u32(p + 1)))
                sh = jit_shape_add(j, sh, get_u32(p + 1));
            break;
        case OP_copy_rest:
            site++;
            break;
        case OP_copy_data_properties:
            if (p[1] != (2 | 1 << 2))
                break;
            if (depth == 3) {
                if (site >= rf->copy_count)
                    return sh;
                for (i = 0; i < RV_COPY_WAYS && rf->copy[site].e[i] && rf->copy[site].e[i]->tgt != sh; i++)
                    ;
                if (i == RV_COPY_WAYS || !rf->copy[site].e[i])
                    return sh;
                sh = rf->copy[site].e[i]->dst;
            }
            site++;
            break;
        default:
            if (depth - pop < 1)
                return sh;
        }
        depth += info->n_push - pop;
        if (depth < 1)
            return sh;
    }
    return sh;
}

/* a new object without properties, or NULL */
static JSObject *jl_object(uint64_t unused, uint64_t unused2, JSContext *ctx)
{
    JSValue v;
    BOOL old = ctx->rt->in_out_of_memory;
    if (jit_fault())
        return NULL;
    ctx->rt->in_out_of_memory = TRUE; /* no exception here */
    v = JS_NewObject(ctx);
    ctx->rt->in_out_of_memory = old;
    return JS_IsException(v) ? NULL : JS_VALUE_GET_OBJ(v);
}

/* {} */
static int jit_empty(Jit *j, uint32_t end, const uint8_t *ip, int d)
{
    JSShape *sh = find_hashed_shape_proto(j->rt, JS_VALUE_GET_OBJ(j->ctx->class_proto[JS_CLASS_OBJECT])), *last;
    int obj;
    if (!sh)
        return jit_window_op(j, end, ip, RV_OBJ, j->total, d);
    jit_shape_id(j, sh);
    last = jit_last_shape(j, end, sh);
    obj = jit_vnew_plain(j, sh, last);
    if (obj >= 0) {
        jit_vset(j, d, obj);
        return end;
    }
    jit_settle(j);
    obj = jit_galloc(j);
    if ((last == sh && sh->inline_grew) ||
        offsetof(JSObject, u) + sizeof(JSProperty) * (size_t)last->prop_size > JS_OBJ_INLINE_MAX_SIZE) {
        jit_leaf(j, jl_object, -1, -1, 0, obj);
        jit_no_memory(j, obj);
    } else {
        jit_object(j, sh, last->prop_size, obj, NULL);
    }
    jit_assign(j, d, (JV){ .type = T_OBJ, .kind = K_REG, .reg = obj, .x = jit_low(sh) }, NULL);
    return end;
}

/* the key atom that p, the object in slot o, has already gets the value v, as defining it does */
static BOOL jit_deff_again(Jit *j, int o, JSObject *p, JSShape *sh, JSAtom atom, JOp *v)
{
    JSProperty *pr;
    JSShapeProperty *prs = find_own_property(&pr, p, atom);
    int g, b;
    if (!prs || prs->flags != JS_PROP_C_W_E)
        return FALSE;
    g = jit_g(j, o);
    jit_shape(j, o, g, sh);
    e_cmp16(j, g, offsetof(JSObject, class_id), JS_CLASS_OBJECT);
    jit_jcc(j, CC_NE, jit_fail(j));
    b = jit_galloc(j);
    e_load(j, 1, b, g, offsetof(JSObject, prop));
    jit_write(j, v, b, -1, (pr - p->prop) * 16, &pr->u.value);
    return TRUE;
}

#define JIT_COPY_MAX 16 /* the most properties of a spread copied in place */

/* COPYS: the target, the source and null under the slot ip[0] */
static int jit_copys(Jit *j, uint32_t end, const uint8_t *ip)
{
    int o = (int8_t)ip[0] + j->base - 3, s = o + 1, site = get_u16(ip + 1), t, to, i, gs, gt, pb, b;
    const JSValue *h;
    JSShape *tsh, *ssh;
    JSObject *ps;
    RVCopyEntry *e = NULL;
    uint8_t *at;

    to = jit_need(j, o);
    t = jit_need(j, s);
    if (to < 0 || t < 0 || jit_need(j, o + 2) < 0)
        return J_LATER;
    if (to != T_OBJ || j->v[jroot(j, o + 2)].type != T_NULL)
        goto slow;
    if (t == T_NULL || t == T_UNDEF)
        return end;
    if (t != T_OBJ || j->depth >= jit_guesses(j) || site == 0xffff)
        goto slow;
    h = jhint(j, s);
    if (!h)
        return J_LATER;
    ps = JS_VALUE_GET_OBJ(*h);
    ssh = jit_shape_now(j, s, ps);
    i = jit_x_of(&j->v[jroot(j, o)]);
    if (i) {
        tsh = (JSShape *)((uintptr_t)ps >> 32 << 32 | (uint32_t)i);
    } else {
        h = jhint(j, o);
        if (!h)
            return J_LATER;
        tsh = JS_VALUE_GET_OBJ(*h)->shape;
    }
    if (ps->class_id != JS_CLASS_OBJECT || o == s)
        goto slow;
    for (i = 0; i < RV_COPY_WAYS && (e = j->f->rf->copy[site].e[i]) != NULL; i++) {
        if (e->tgt == tsh && e->src == ssh)
            break;
    }
    if (i == RV_COPY_WAYS || !e || e->n > JIT_COPY_MAX || e->dst == tsh)
        goto slow;
    for (i = 0; i < e->n; i++) {
        if (e->map[i] < tsh->prop_count) /* a value that goes away */
            goto slow;
    }

    gs = jit_g(j, s);
    jit_shape(j, s, gs, ssh);
    e_cmp16(j, gs, offsetof(JSObject, class_id), JS_CLASS_OBJECT);
    jit_jcc(j, CC_NE, jit_fail(j));
    gt = jit_g(j, o);
    jit_shape(j, o, gt, tsh);
    e_cmp16(j, gt, offsetof(JSObject, class_id), JS_CLASS_OBJECT);
    jit_jcc(j, CC_NE, jit_fail(j));
    e_load(j, 0, JR_X, gt, jit_layout.at);
    e_alui(j, 0, X_AND, JR_X, jit_layout.exotic | jit_layout.extensible | jit_layout.proto);
    e_alui(j, 0, X_CMP, JR_X, jit_layout.extensible);
    jit_jcc(j, CC_NE, jit_fail(j));
    jit_shape_id(j, e->dst);
    b = jit_galloc(j);
    if (e->dst->prop_size != tsh->prop_size) {
        jit_leaf(j, jl_grow, gt, -1, jit_low(e->dst), b);
        jit_no_memory(j, b);
    } else {
        e_load(j, 1, b, gt, offsetof(JSObject, prop));
    }
    pb = jit_galloc(j);
    e_load(j, 1, pb, gs, offsetof(JSObject, prop));
    for (i = 0; i < e->n; i++) {
        if (e->map[i] == RV_COPY_NONE)
            continue;
        e_movups_load(j, 0, pb, -1, i * 16);
        e_movups_store(j, 0, b, -1, e->map[i] * 16);
        e_alumi(j, 0, X_CMP, pb, -1, i * 16 + 8, 0);
        at = e_jcc8(j, CC_GE);
        e_load(j, 1, JR_X, pb, i * 16);
        jit_incref(j, JR_X);
        e_here8(j, at);
    }
    jit_to_shape(j, o, gt, tsh, e->dst);
    return end;
 slow:
    jit_rare(j, end, ip, RV_COPYS, -1);
    return end;
}

/* The elements of the array ps go to the end of pt, a new array with as many elements as its length says: how
   many it has then, or -1 with nothing done when there is no memory. */
static int64_t jl_append(JSObject *pt, JSObject *ps, JSContext *ctx)
{
    uint32_t n = ps->u.array.count, pos = pt->u.array.count;
    BOOL old = ctx->rt->in_out_of_memory;
    int ret;
    if (pos + n > pt->u.array.u1.size) {
        if (jit_fault())
            return -1;
        ctx->rt->in_out_of_memory = TRUE; /* no exception here */
        ret = expand_fast_array_append(ctx, pt, pos + n);
        ctx->rt->in_out_of_memory = old;
        if (ret)
            return -1;
    }
    js_dup_values(pt->u.array.u.values + pos, ps->u.array.u.values, n);
    pt->u.array.count = pos + n;
    pt->prop[0].u.value = JS_NewInt32(ctx, pos + n);
    return pos + n;
}

/* W_APPEND: the array, how many elements it has and the value of the spread, which goes away, under the slot
   ip[0] */
static int jit_spread_append(Jit *j, uint32_t end, const uint8_t *ip)
{
    int o = (int8_t)ip[0] + j->base - 3, t, to, tn, gt, gs, r, c;
    const JSValue *h;

    to = jit_need(j, o);
    tn = jit_need(j, o + 1);
    t = jit_need(j, o + 2);
    if (to < 0 || tn < 0 || t < 0)
        return J_LATER;
    if (to != T_OBJ || tn != T_INT || t != T_OBJ || j->depth >= jit_guesses(j) ||
        !(j->v[o].flags & JF_ARR) || jit_x_of(&j->v[o]) != jit_low(j->ctx->array_shape))
        goto slow;
    h = jhint(j, o + 2);
    if (!h)
        return J_LATER;
    if (!rv_callv_array(j->ctx, *h) || jit_shape_now(j, o + 2, JS_VALUE_GET_OBJ(*h)) != j->ctx->array_shape)
        goto slow;
    gs = jit_g(j, o + 2);
    jit_spreadable(j, o + 2, gs, -1);
    gt = jit_g(j, o);
    /* nobody else has the array that is made */
    r = jit_g(j, o + 1);
    e_cmpm(j, 0, r, gt, offsetof(JSObject, u.array.count));
    jit_jcc(j, CC_NE, jit_fail(j));
    jit_spread_plain(j);
    j->pin = 1u << gs | 1u << gt;
    r = jit_galloc(j);
    jit_leaf(j, jl_append, gt, gs, 0, r);
    c = jit_cold(j, C_EXIT);
    e_alu(j, 1, X_TEST, r, r);
    jit_jcc(j, CC_S, c);
    j->pin = 1u << r;
    jit_consume(j, o + 2);
    jit_assign(j, o + 1, (JV){ .type = T_INT, .kind = K_REG, .reg = r }, NULL);
    return end;
 slow:
    return jit_rare(j, end, ip, RV_W_APPEND, -1);
}

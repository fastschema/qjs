/* Objects that are not made. Included by regvm-jit-ops.h.

   An object that a function makes and that only code compiled into it reads needs no memory: the compiler keeps
   its fields like locals, in registers mostly. It is made when something else gets it.

   Jit.v has such an object in the slots from JIT_SLOTS on. The first slot of it, the header, is K_HEAD: x is its
   JVKind and reg how many slots it has after this one, for its fields in the order of the shape. They are as
   the slots of locals: a value with a reference of its own, or with JF_OWED. A slot of a frame, or a field, that
   has the object is K_VIRT, and x is the slot of the header: two slots with the same header have the same object.
   So the states of stubs and versions have these objects as they have everything else.

   The memory of a field that has no register is above all frames that the function and what is compiled into it
   can have. A call of other code would write there, so the objects are made before each call and each helper that
   can run code (jit_flush1, jit_flush_below). Slot JIT_SLOTS says whether that memory is there: see jit_vroom.

   To make an object cannot fail (jl_vnew), so it can be done anywhere in an instruction, and nothing has to be
   undone. When machine code is left, jit_to_loop makes them. */

enum { V_PLAIN = 1, V_ARRAY, V_FUNC }; /* V_FUNC: regvm-jit-vfunc.h */
enum { V_ROOM = 1, V_NO_ROOM };
#define JIT_VFIELDS 16 /* of one object */
#define JIT_VMORE 4     /* and room for so many more than its first shape has */

static BOOL jit_vfits(int room) { return offsetof(JSObject, u) + sizeof(JSProperty) * (size_t)room <= JS_OBJ_INLINE_MAX_SIZE; }

#ifdef JIT_STATS
static uint32_t jit_vcount[2][256]; /* objects that were not made, and those that were after all, by instruction */
#endif

static const JVKind *jit_vkind_of(Jit *j, int h) { return &j->vkind[j->v[h].x]; }

/* the number of the kind k, or -1 when there are too many */
static int jit_vkind(Jit *j, JVKind k)
{
    int i;
    for (i = j->nvkind - 1; i >= 0; i--) {
        const JVKind *q = &j->vkind[i];
        if (q->type == k.type && q->n == k.n && q->sh == k.sh && q->room == k.room)
            return i;
    }
    if (j->nvkind == JIT_VKINDS)
        return -1;
    j->vkind[j->nvkind] = k;
    return j->nvkind++;
}

/* the header of the object that slot i has, or -1 when it is not such an object */
static int jit_vof(Jit *j, int i)
{
    i = jroot(j, i);
    return j->v[i].kind == K_VIRT ? (int)j->v[i].x : -1;
}
static BOOL jit_vplain(Jit *j, int h) { return h >= 0 && jit_vkind_of(j, h)->type == V_PLAIN; }

/* ---- making one ---- */

/* As jl_new and jl_array_of, for an object that there must be: when there is no memory below the limit it goes
   over it. Machine code ends at the next poll then (jit_loop_at), and the next one that the loop makes fails. */
static JSObject *jl_vclosure(JSContext *ctx, const JClosure *q);
static JSObject *jl_vnew(const JVKind *k, uint64_t unused, JSContext *ctx)
{
    JSHeap *heap = &ctx->rt->malloc_ctx.heap;
    BOOL old = ctx->rt->in_out_of_memory;
    size_t limit = heap->limit, set = heap->limit_set;
    JSObject *p;
    if (k->type == V_PLAIN) {
        p = jl_new(k->sh, 0, ctx, k->room);
    } else {
        ctx->rt->in_out_of_memory = TRUE; /* no exception here */
        p = jit_fault() ? NULL : k->type == V_ARRAY ? js_array_with_room(ctx, k->n, k->n) :
            jl_vclosure(ctx, (const JClosure *)k->sh);
        ctx->rt->in_out_of_memory = old;
    }
    if (likely(p))
        return p;
    ctx->rt->in_out_of_memory = TRUE;
    heap->limit = heap->limit_set = (size_t)-1;
    if (k->type == V_ARRAY) {
        p = js_array_with_room(ctx, k->n, k->n);
    } else if (k->type == V_FUNC) {
        p = jl_vclosure(ctx, (const JClosure *)k->sh);
    } else {
        JSValue v = js_new_object_room(ctx, js_dup_shape(k->sh), k->room);
        p = JS_IsException(v) ? NULL : JS_VALUE_GET_OBJ(v);
    }
    heap->limit = limit;
    heap->limit_set = set;
    ctx->rt->in_out_of_memory = old;
    if (!p)
        abort();
    if (heap->count > limit)
        ctx->rt->poll_left = 0;
    return p;
}

/* the field slot f goes to base + disp, with its reference. Only JR_X and JR_Y change. */
static void jit_vfill(Jit *j, int f, int base, int32_t disp)
{
    const JV *v = &j->v[f];
    if (v->type == T_UNK) {
        e_load(j, 1, JR_X, JR_F, HOME(f));
        e_load(j, 1, JR_Y, JR_F, HOME(f) + 8);
        e_store(j, 1, JR_X, base, disp);
        e_store(j, 1, JR_Y, base, disp + 8);
        return;
    }
    if (v->kind == K_REG && v->type == T_F64) {
        e_movsd_store(j, v->reg, base, -1, disp);
    } else if (v->kind == K_REG) {
        e_store(j, 1, v->reg, base, disp);
    } else if (v->type == T_NULL || v->type == T_UNDEF) {
        e_stim(j, 1, base, -1, disp, 0);
    } else if (v->kind == K_IMM && v->type != T_F64) {
        e_stim(j, 1, base, -1, disp, v->x);
    } else {
        if (v->kind == K_IMM)
            e_movi(j, JR_X, j->dbl[v->x]);
        else if (v->flags & JF_DIRTY)
            e_ptr(j, JR_X, (void *)((uintptr_t)j->rt >> 32 << 32 | v->x));
        else
            e_load(j, 1, JR_X, JR_F, HOME(f));
        e_store(j, 1, JR_X, base, disp);
    }
    e_stim(j, 1, base, -1, disp + 8, jt_tag[v->type]);
}

/* the last slots that nothing uses are not in the state */
static void jit_vtrim(Jit *j)
{
    while (j->nv > 1 && j->v[JIT_SLOTS + j->nv - 1].kind != K_HEAD) {
        int i, h = JIT_SLOTS + j->nv - 1;
        for (i = h; i > JIT_SLOTS && j->v[i].kind != K_HEAD; i--)
            ;
        if (i > JIT_SLOTS && i + j->v[i].reg >= h)
            break;
        j->nv--;
    }
}

/* the slots of the object h are free */
static void jit_vgone(Jit *j, int h)
{
    int i, n = j->v[h].reg;
    for (i = h; i <= h + n; i++)
        jit_drop(j, i);
    jit_vtrim(j);
}

/* The object h is made, and the slots that have it get it. What is pinned stays so. */
static void jit_vframes(Jit *j, int h);
static void jit_vfunc_new(Jit *j, int h, int obj);
static void jit_vmake(Jit *j, int h)
{
    const JVKind k = *jit_vkind_of(j, h);
    uint32_t pin = j->pin, xpin = j->xpin, x;
    int i, obj, base, disp = offsetof(JSObject, u), first = -1;
    uint8_t flags = k.type == V_ARRAY ? JF_ARR : 0;

    jit_vframes(j, h);
    if (j->v[h].kind != K_HEAD)
        return;
    for (i = h + 1; i <= h + k.n; i++) {
        if (j->v[i].kind == K_VIRT)
            jit_vmake(j, j->v[i].x);
    }
    for (i = 0; i < j->total; i++) {
        if (j->v[i].kind == K_ALIAS && (int)j->v[i].x > h && (int)j->v[i].x <= h + k.n) {
            jit_own_copy(j, i, FALSE);
            j->pin = pin;
            j->xpin = xpin;
        }
    }
#ifdef JIT_STATS
    if (!*jit_why)
        WHY("made");
    jit_count(j, jit_vcount[1]);
#endif
    /* it can start a collection, which frees */
    jit_settle(j);
    obj = base = jit_galloc(j);
    x = jit_low(k.type == V_FUNC ? ((const JClosure *)k.sh)->sh : k.sh);
    if (k.type == V_FUNC) {
        jit_vfunc_new(j, h, obj);
    } else if (k.type == V_ARRAY) {
        jit_new_array(j, k.n, obj, jit_vkind_of(j, h));
        if (k.n) {
            base = jit_galloc(j);
            e_load(j, 1, base, obj, offsetof(JSObject, u.array.u.values));
        }
        disp = 0;
    } else {
        jit_object(j, k.sh, k.room, obj, jit_vkind_of(j, h));
    }
    for (i = 0; i < k.n && k.type != V_FUNC; i++)
        jit_vfill(j, h + 1 + i, base, disp + i * 16);
    jit_vgone(j, h);
    for (i = 0; jit_each(j, &i); i++) {
        JV *v = &j->v[i];
        if (v->kind != K_VIRT || (int)v->x != h)
            continue;
        j->hinted[i] = 0;
        if (first < 0) {
            first = i;
            *v = (JV){ .type = T_OBJ, .kind = K_REG, .reg = obj, .flags = flags | JF_DIRTY, .x = x };
            j->gmap[obj] = i + 1;
            continue;
        }
        *v = (JV){ .type = T_OBJ, .flags = flags, .x = x };
        e_store(j, 1, obj, JR_F, HOME(i));
        e_stim(j, 1, JR_F, -1, HOME(i) + 8, JS_TAG_OBJECT);
        jit_incref(j, obj);
    }
    if (first < 0)
        JIT_BUG(j);
    j->pin = pin;
    j->xpin = xpin;
    j->vmade = TRUE;
    j->change++;
#ifdef JIT_STATS
#endif
}

static void jit_vsweep1(Jit *j);
/* all that are left are made */
static void jit_vall(Jit *j)
{
    int i;
    jit_frames_real(j);
    if (j->nv <= 1)
        return;
    jit_vsweep1(j);
    for (i = 0; jit_each(j, &i); i++) {
        if (j->v[i].kind == K_VIRT)
            jit_vmake(j, j->v[i].x);
    }
}
/* the ones that slot i has are */
static void jit_vreal(Jit *j, int i)
{
    i = jit_vof(j, i);
    if (i >= 0)
        jit_vmake(j, i);
}

/* ---- the end of one ---- */

static void jit_vmark(Jit *j, int h, uint8_t *used)
{
    int i;
    if (used[h - JIT_SLOTS])
        return;
    used[h - JIT_SLOTS] = 1;
    for (i = h + 1; i <= h + j->v[h].reg; i++) {
        if (j->v[i].kind == K_VIRT)
            jit_vmark(j, j->v[i].x, used);
    }
}

/* Objects that no slot has are gone: their fields are given back. A field that a slot is a copy of moves to that
   slot. What is pinned stays so. */
static void jit_vsweep1(Jit *j)
{
    uint8_t used[JIT_VSLOTS];
    uint32_t pin = j->pin, xpin = j->xpin;
    int h, i, f, to;
    BOOL again;
    if (j->nv <= 1)
        return;
    do {
        again = FALSE;
        memset(used, 0, sizeof(used));
        for (i = 0; i < j->total; i++) {
            if (jit_vof(j, i) >= 0)
                jit_vmark(j, jit_vof(j, i), used);
        }
        for (h = JIT_SLOTS + 1; h < JIT_SLOTS + j->nv; h++) {
            BOOL refs = FALSE;
            int end;
            if (j->v[h].kind != K_HEAD || used[h - JIT_SLOTS])
                continue;
            end = h + jit_vkind_of(j, h)->n;
            for (f = h + 1; f <= end; f++) {
                for (i = 0, to = -1; i < j->total; i++) {
                    if (j->v[i].kind != K_ALIAS || (int)j->v[i].x != f)
                        continue;
                    if (to >= 0)
                        jit_own_copy(j, to, FALSE);
                    to = i;
                    j->pin = pin;
                    j->xpin = xpin;
                }
                if (to >= 0) {
                    j->v[to] = (JV){ 0 };
                    jit_shift_slot(j, to, f);
                    j->v[f] = (JV){ .type = T_UNDEF, .kind = K_IMM, .flags = JF_DIRTY };
                    j->pin = pin;
                    j->xpin = xpin;
                }
                refs |= T_IS_REF(j->v[f].type) && j->v[f].kind != K_VIRT && !(j->v[f].flags & JF_HELD);
            }
            if (refs)
                jit_settle(j);
            for (f = h + 1; f <= end; f++) {
                jit_release(j, f);
                jit_drop(j, f);
            }
            jit_vgone(j, h);
            /* what the fields had can be gone now too, or has a slot */
            again = TRUE;
            break;
        }
    } while (again);
}
static void jit_vsweep(Jit *j) { jit_vsweep1(j); }

/* ---- a new one ---- */

/* Whether the memory for fields is there. The other way is a version that makes its objects. */
static BOOL jit_vroom(Jit *j)
{
    JV *v = &j->v[JIT_SLOTS];
    int c;
    if (j->nv)
        return v->x == V_ROOM;
    j->nv = 1;
    j->hinted[JIT_SLOTS] = 0;
    *v = (JV){ .type = T_INT, .kind = K_HEAD, .x = V_NO_ROOM };
    j->change++;
    c = jit_fail(j);
    v->x = V_ROOM;
    j->change++;
    e_lea(j, 1, JR_Y, JR_F, HOME(JIT_ALL));
    e_cmpm(j, 1, JR_Y, JR_RT, offsetof(JSRuntime, rv_end));
    jit_jcc(j, CC_A, c);
    return TRUE;
}

/* The header of a new object of the kind k with room for cap fields, or -1. Its fields are undefined: nothing is
   in them yet. */
static int jit_vnew(Jit *j, JVKind k, int cap)
{
    int h, i, n, x;
#ifdef JIT_NO_VIRTUAL
    return -1;
#endif
    if (cap > JIT_VFIELDS || k.n > cap || !j->f->rf || (x = jit_vkind(j, k)) < 0 || !jit_vroom(j))
        return -1;
    /* the first place that is large enough */
    for (h = i = JIT_SLOTS + 1, n = 0; i < JIT_ALL && n <= cap; ) {
        if (i < JIT_SLOTS + j->nv && j->v[i].kind == K_HEAD) {
            i += j->v[i].reg + 1;
            h = i;
            n = 0;
        } else {
            i++;
            n++;
        }
    }
    if (n <= cap)
        return -1;
    j->nv = max_int(j->nv, h + 1 + cap - JIT_SLOTS);
    memset(&j->v[h], 0, (1 + cap) * sizeof(JV));
    memset(&j->hinted[h], 0, 1 + cap);
    j->v[h] = (JV){ .type = T_INT, .kind = K_HEAD, .reg = cap, .x = x };
    for (i = 1; i <= k.n; i++)
        j->v[h + i] = (JV){ .type = T_UNDEF, .kind = K_IMM, .flags = JF_DIRTY };
    j->change++;
#ifdef JIT_STATS
    WHY("not made");
    jit_count(j, jit_vcount[0]);
#endif
    return h;
}

/* a plain object of the shape sh, in a block for as many properties as last has */
static int jit_vnew_plain(Jit *j, JSShape *sh, const JSShape *last)
{
    int i, room = max_int(sh->prop_size, last->prop_size);
    JSShapeProperty *prs = get_shape_prop(sh);
    if (!sh->is_hashed || room > JIT_VFIELDS || sh->prop_count > room || !jit_vfits(room))
        return -1;
    for (i = 0; i < sh->prop_count; i++) {
        if (prs[i].atom == JS_ATOM_NULL || (prs[i].flags & JS_PROP_TMASK))
            return -1;
    }
    jit_shape_id(j, sh);
    return jit_vnew(j, (JVKind){ .type = V_PLAIN, .n = sh->prop_count, .room = room, .sh = sh },
                    min_int(JIT_VFIELDS, room + JIT_VMORE));
}

/* an array with n elements */
#define JIT_VELEMS 8
static int jit_vnew_array(Jit *j, int n)
{
    JSShape *sh = j->ctx->array_shape;
    if (!n || n > JIT_VELEMS)
        return -1;
    jit_shape_id(j, sh);
    return jit_vnew(j, (JVKind){ .type = V_ARRAY, .n = n, .sh = sh }, n);
}

/* slot i gets the object h. What it had is given back. */
static void jit_vset(Jit *j, int i, int h)
{
    jit_assign(j, i, (JV){ .type = T_OBJ, .kind = K_VIRT, .x = h }, NULL);
}

/* The field slot f, which is free, gets the value of slot s: a temp moves, and of everything else it is a copy. */
static void jit_vput(Jit *j, int f, int s)
{
    JV v, *r;
    int root, n, src;
    j->pin = j->xpin = 0;
    if (IS_TEMP(s) && j->v[s].kind != K_ALIAS)
        jit_unalias(j, s);
    j->pin = j->xpin = 0;
    memset(&j->v[f], 0, sizeof(JV));
    if (IS_TEMP(s) && j->v[s].kind != K_ALIAS) {
        jit_shift_slot(j, f, s);
        return;
    }
    root = jroot(j, s);
    r = &j->v[root];
    j->hint[f] = j->hint[root];
    j->hinted[f] = j->hinted[root];
    if (r->type == T_UNK) {
        e_copy16(j, HOME(root), HOME(f));
        e_load(j, 0, JR_X, JR_F, HOME(f) + 8);
        e_alu(j, 0, X_TEST, JR_X, JR_X);
        src = e_jcc(j, CC_NS);
        e_load(j, 1, JR_X, JR_F, HOME(f));
        jit_incref(j, JR_X);
        e_patch(j, src, j->p - j->buf);
        v = (JV){ 0 };
    } else if (r->kind == K_VIRT) {
        v = *r;
    } else if (r->kind == K_IMM || r->type == T_NULL || r->type == T_UNDEF) {
        v = (JV){ .type = r->type, .kind = K_IMM, .flags = JF_DIRTY, .x = r->kind == K_IMM ? r->x : 0 };
    } else {
        src = r->type == T_F64 ? jit_x(j, root) : jit_g(j, root);
        n = r->type == T_F64 ? jit_xalloc(j) : jit_galloc(j);
        if (r->type == T_F64)
            e_movaps(j, n, src);
        else
            e_mov(j, 1, n, src);
        v = (JV){ .type = r->type, .kind = K_REG, .reg = n, .x = jit_x_of(r),
                  .flags = (r->flags & JF_ARR) | JF_DIRTY | (r->type >= T_OBJ ? JF_OWED : 0), .n = r->n };
        (r->type == T_F64 ? j->xmap : j->gmap)[n] = f + 1;
    }
    j->v[f] = v;
    if (IS_TEMP(s))
        jit_drop(j, s);
    j->pin = j->xpin = 0;
    j->change++;
}

/* whether the object h has the object to in it, or is it */
static BOOL jit_vhas(Jit *j, int h, int to)
{
    int i;
    if (h == to)
        return TRUE;
    for (i = h + 1; i <= h + j->v[h].reg; i++) {
        if (j->v[i].kind == K_VIRT && jit_vhas(j, j->v[i].x, to))
            return TRUE;
    }
    return FALSE;
}

/* The operand v goes to the field f of the object h, over what it had. FALSE, and nothing is done, when the
   object would have itself in it. */
static BOOL jit_vstore(Jit *j, int h, int f, JOp *v, BOOL fresh)
{
    int x = v->k ? -1 : jit_vof(j, v->i);
    if (x >= 0 && jit_vhas(j, x, h))
        return FALSE;
    if (!fresh) {
        jit_unalias(j, f);
        j->pin = j->xpin = 0;
        if (T_IS_REF(j->v[f].type) && j->v[f].kind != K_VIRT) {
            /* the value first: it can be from there */
            jit_settle(j);
            jit_release(j, f);
        }
        jit_drop(j, f);
        j->pin = j->xpin = 0;
    }
    /* nothing to give back: an empty slot would be a value that is not known */
    j->v[f] = (JV){ .type = T_UNDEF, .kind = K_IMM, .flags = JF_DIRTY };
    if (v->k)
        jit_const(j, 0, f, v->kx);
    else
        jit_vput(j, f, v->i);
    j->pin = j->xpin = 0;
    return TRUE;
}

/* ---- instructions ---- */

/* the place of the property atom in sh, or -1 */
static int jit_vprop(JSShape *sh, JSAtom atom)
{
    JSShapeProperty *prs = get_shape_prop(sh);
    uint32_t h = sh->hash_table[(uintptr_t)atom & sh->prop_hash_mask];
    while (h && prs[h - 1].atom != atom)
        h = prs[h - 1].hash_next;
    return (int)h - 1;
}

/* slot d gets a copy of the field f of an object that slot o has, which is given back when temp */
static int jit_vread(Jit *j, uint32_t end, int d, int o, int f, BOOL temp)
{
    if (!IS_TEMP(d)) {
        int r = jit_copy(j, end, d, f);
        if (r >= 0 && temp)
            jit_consume(j, o);
        return r;
    }
    if (temp)
        jit_consume(j, o);
    jit_unalias(j, d);
    jit_drop(j, d);
    j->v[d] = (JV){ .kind = K_ALIAS, .x = f };
    return end;
}

static int jit_vgetf(Jit *j, uint32_t end, int h, int d, int o, JSAtom atom, BOOL temp)
{
    JSShape *sh = jit_vkind_of(j, h)->sh;
    JSObject *q;
    JSProperty *pr = NULL;
    JSShapeProperty *prs;
    JSAtom by = JS_ATOM_NULL;
    JSValue name;
    int i, n;
    if (atom == JS_ATOM_stack)
        return J_NOT;
    for (n = 0; n < 2; n++) {
        i = jit_vprop(sh, atom);
        if (i >= 0)
            return jit_vread(j, end, d, o, h + 1 + i, temp);
        for (q = jit_up(sh), prs = NULL; q; q = jit_up(q->shape)) {
            prs = find_own_property(&pr, q, atom);
            if (prs)
                break;
            WHY("exotic");
            if (q->is_exotic && !goasm_field_goes_on(q, atom))
                return J_NOT;
            WHY("");
        }
        if (!prs || (prs->flags & JS_PROP_TMASK) != JS_PROP_GETSET)
            break;
        by = jit_accessor_key(j, pr->u.getset.getter, FALSE, &name);
        WHY("getter");
        if (n || by == JS_ATOM_NULL || !JS_IsUndefined(name) || j->depth >= 2)
            return J_NOT;
        /* any function with this bytecode, as in jit_accessor */
        jit_epoch(j);
        e_movp(j, JR_X, &pr->u);
        e_load(j, 1, JR_X, JR_X, offsetof(JSProperty, u.getset.getter));
        e_alu(j, 1, X_TEST, JR_X, JR_X);
        jit_jcc(j, CC_E, jit_fail(j));
        e_ptr(j, JR_Y, pr->u.getset.getter->u.func.function_bytecode);
        e_cmpm(j, 1, JR_Y, JR_X, offsetof(JSObject, u.func.function_bytecode));
        jit_jcc(j, CC_NE, jit_fail(j));
        atom = by;
    }
    WHY("special");
    if (prs && (prs->flags & JS_PROP_TMASK))
        return J_NOT;
    WHY("");
    return jit_getf_from(j, end, d, temp ? o : -1, -1, atom, q, pr);
}

/* A new field atom of the object h with the value v. chain: it is a store, which a prototype can have a word in.
   FALSE: nothing is done. */
static BOOL jit_vadd(Jit *j, int h, JSAtom atom, JOp *v, BOOL chain)
{
    JVKind k = *jit_vkind_of(j, h);
    JSObject *p;
    JSProperty *pr;
    JSShapeProperty *prs;
    JSShape *sh1;
    int x = v->k ? -1 : jit_vof(j, v->i);
    WHY("room");
    if (k.n >= j->v[h].reg || __JS_AtomIsTaggedInt(atom) || (x >= 0 && jit_vhas(j, x, h)))
        return FALSE;
    for (p = k.sh->proto; chain && p; p = jit_up(p->shape)) {
        jit_rely(p);
        if (p->is_exotic && !goasm_field_goes_on(p, atom))
            return FALSE;
        prs = find_own_property(&pr, p, atom);
        if (prs && (prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE)) != JS_PROP_WRITABLE)
            return FALSE;
        if (prs)
            break;
    }
    sh1 = jit_shape_add(j, k.sh, atom);
    if (j->failed || sh1->prop_count != k.n + 1)
        return FALSE;
    k.sh = sh1;
    k.n++;
    k.room = max_int(k.room, sh1->prop_size);
    if (!jit_vfits(k.room))
        return FALSE;
    x = jit_vkind(j, k);
    if (x < 0)
        return FALSE;
    WHY("");
    if (chain)
        jit_epoch(j);
    jit_vstore(j, h, h + k.n, v, TRUE);
    j->v[h].x = x;
    j->change++;
    return TRUE;
}

/* PUTF and DEFF of the operand v */
static int jit_vputf(Jit *j, uint32_t end, int h, int o, JSAtom atom, JOp *v, BOOL put)
{
    JSShape *sh = jit_vkind_of(j, h)->sh;
    int i = jit_vprop(sh, atom), flags;
    if (!jop_need(j, v))
        return J_LATER;
    if (i >= 0) {
        flags = get_shape_prop(sh)[i].flags;
        if (put ? (flags & (JS_PROP_WRITABLE | JS_PROP_LENGTH)) != JS_PROP_WRITABLE : flags != JS_PROP_C_W_E)
            return J_NOT;
        if (!jit_vstore(j, h, h + 1 + i, v, FALSE))
            return J_NOT;
    } else if (!jit_vadd(j, h, atom, v, put)) {
        return J_NOT;
    }
    if (put)
        jit_consume(j, o);
    return end;
}

/* a === b, and a == b when that is the same. -1 when it is not known. */
static int jit_vsame(Jit *j, JOp *a, JOp *b, BOOL strict)
{
    int x = a->k ? -1 : jit_vof(j, a->i), y = b->k ? -1 : jit_vof(j, b->i), t;
    JOp *o = x >= 0 ? b : a;
    if (x >= 0 && y >= 0)
        return x == y;
    t = o->k ? jt_of(*o->k) : j->v[jroot(j, o->i)].type;
    if (o->k && t == T_UNK && !strict)
        return -1;
    if (!o->k && t == T_UNK)
        return -1;
    return strict || t == T_OBJ || t == T_NULL || t == T_UNDEF ? 0 : -1;
}

/* a instanceof b for the object h in slot a */
static int jit_vinstof(Jit *j, uint32_t end, int h, int d, int a, int b)
{
    JSObject *f, *p, *q, *proto;
    const JSValue *hb = jhint(j, b);
    JCond c = { JC_CONST, 0, 0, -1 };
    if (jit_need(j, b) != T_OBJ || !hb || j->depth >= 2 || j->f->objects >= JIT_OBJECTS)
        return J_NOT;
    f = JS_VALUE_GET_OBJ(*hb);
    if (f->class_id != JS_CLASS_BYTECODE_FUNCTION || !jit_plain_has_instance(j, f) || !jit_plain_proto(f))
        return J_NOT;
    p = jit_up(jit_vkind_of(j, h)->sh);
    for (q = p; q; q = jit_up(q->shape)) {
        if (q->is_exotic && !q->fast_array)
            return J_NOT;
    }
    jit_same(j, b, f);
    proto = jit_ctor_proto(j, f);
    for (q = p; q; q = q->shape->proto)
        c.val |= q == proto;
    jit_consume(j, a);
    jit_consume(j, b);
    jit_setbool(j, d, c, 0);
    return end;
}

/* d = o[k] and o.length of the array h in slot o, where the element is known */
static int jit_vgetel(Jit *j, uint32_t end, int h, int d, int o, JOp *key, BOOL temp)
{
    int32_t k;
    if (!jop_need(j, key) || key->t != T_INT || !jop_imm(j, key, &k) || k < 0 || k >= jit_vkind_of(j, h)->n)
        return J_NOT;
    if (!key->k)
        jit_consume(j, key->i);
    return jit_vread(j, end, d, o, h + 1 + k, temp);
}
static int jit_vlength(Jit *j, uint32_t end, int h, int d, int o, BOOL temp)
{
    int n = jit_vkind_of(j, h)->n;
    JSValue v = JS_NewInt32(j->ctx, n);
    if (temp)
        jit_consume(j, o);
    jit_assign(j, d, (JV){ .type = T_INT, .kind = K_IMM, .x = n }, &v);
    return end;
}

/* The record of an array pattern is the array in slot i, next and a catch offset that has the index. When the
   compiler knows the index, the offset is a K_IMM of T_CATCH. This is for the code that does not know it. */
static void jit_rec_out(Jit *j, int i)
{
    JSValue v = j->hint[i];
    BOOL known = j->hinted[i];
    if (j->v[i].type != T_CATCH)
        return;
    if (j->v[i].kind == K_IMM) {
        v = JS_MKVAL(JS_TAG_CATCH_OFFSET, j->v[i].x);
        known = TRUE;
    }
    jit_store(j, i);
    jit_drop(j, i);
    j->hint[i] = v;
    j->hinted[i] = known;
}
/* DSTART: as jit_dstart, for an array in slot i that is not made */
static int jit_vdstart(Jit *j, uint32_t end, int i)
{
    JSObject a, *proto = j->ctx->array_shape->proto, *iter;
    JSProperty *pv, *pn;
    JSValue next;
    int ok;
    if (j->depth >= 2 || j->f->objects >= JIT_OBJECTS)
        return J_NOT;
    memset(&a, 0, sizeof(a));
    a.class_id = JS_CLASS_ARRAY;
    a.fast_array = TRUE;
    a.shape = j->ctx->array_shape;
    ok = js_dst_ok(j->ctx, JS_MKPTR(JS_TAG_OBJECT, &a), &next);
    if (ok < 0)
        JS_FreeValue(j->ctx, JS_GetException(j->ctx));
    if (ok <= 0)
        return J_NOT;
    jit_pin(j, next);
    iter = JS_VALUE_GET_OBJ(j->ctx->class_proto[JS_CLASS_ARRAY_ITERATOR]);
    jit_rely(proto); /* their properties stay where they are */
    jit_rely(iter);
    find_own_property(&pv, proto, JS_ATOM_Symbol_iterator);
    find_own_property(&pn, iter, JS_ATOM_next);
    jit_epoch(j);
    jit_still(j, &pv->u.value, JS_VALUE_GET_OBJ(j->ctx->array_proto_values));
    jit_still(j, &pn->u.value, JS_VALUE_GET_OBJ(next));
    jit_known(j, JS_VALUE_GET_OBJ(next));
    jit_own_copy(j, i, FALSE);
    jit_drop(j, i + 1);
    jit_drop(j, i + 2);
    jit_set_fun(j, i + 1, (JV){ .type = T_OBJ, .flags = JF_FUN | JF_OWED | JF_DIRTY,
                                .x = jit_low(JS_VALUE_GET_OBJ(next)) }, &next);
    j->v[i + 2] = (JV){ .type = T_CATCH, .kind = K_IMM, .flags = JF_DIRTY, .x = JS_VALUE_GET_INT(JS_DST_REC(0)) };
    j->change++;
    return end;
}
/* DNEXT and W_FOR_OF_NEXT: the next element of the record at i */
static int jit_vdnext(Jit *j, uint32_t end, int h, int d, int i, BOOL flag)
{
    const JSValue undef = JS_UNDEFINED;
    JSValue done;
    JV *c = &j->v[i + 2];
    uint32_t n;
    if (c->type != T_CATCH || c->kind != K_IMM)
        return J_NOT;
    n = -(int32_t)c->x - 1;
    done = JS_NewBool(j->ctx, n >= jit_vkind_of(j, h)->n);
    if (JS_VALUE_GET_BOOL(done)) {
        jit_drop(j, i);
        j->v[i] = (JV){ .type = T_UNDEF, .kind = K_IMM, .flags = JF_DIRTY };
        jit_assign(j, d, (JV){ .type = T_UNDEF, .kind = K_IMM }, &undef);
    } else {
        c->x--;
        c->flags |= JF_DIRTY;
        j->change++;
        jit_unalias(j, d);
        jit_drop(j, d);
        j->v[d] = (JV){ .kind = K_ALIAS, .x = h + 1 + n };
    }
    if (flag)
        jit_assign(j, d + 1, (JV){ .type = T_BOOL, .kind = K_IMM, .x = JS_VALUE_GET_BOOL(done) }, &done);
    return end;
}
/* W_ITERATOR_CLOSE: nothing to call */
static int jit_vclose(Jit *j, uint32_t end, int i)
{
    JSObject *p;
    if (j->v[i + 2].type != T_CATCH || js_dst_has_return(j->ctx) || j->depth >= 2)
        return J_NOT;
    for (p = JS_VALUE_GET_OBJ(j->ctx->class_proto[JS_CLASS_ARRAY_ITERATOR]); p; p = p->shape->proto)
        jit_rely(p);
    jit_epoch(j);
    jit_consume(j, i + 1);
    jit_consume(j, i);
    jit_drop(j, i + 2);
    return end;
}

/* The instruction at pc when it has such an object as an operand and can do without the real one. J_NOT: nothing
   is done. */
static int jit_vop(Jit *j, uint32_t pc)
{
    const uint8_t *ip = j->f->ops + pc + 1;
    int op = ip[-1], h, n, neg;
    JOp a, b;
    JCond c = { JC_CONST, 0, 0, -1 };
#define S(n) ((int8_t)ip[n] + j->base)
#define LEN(n) (pc + 1 + (n))
    switch (op) {
    case RV_GETF: case RV_GETFL: case RV_GETFT:
        h = jit_vof(j, S(1));
        if (h >= 0 && jit_vkind_of(j, h)->type == V_ARRAY && get_u32(ip + 2) == JS_ATOM_length)
            return jit_vlength(j, LEN(14), h, S(0), S(1), op == RV_GETFT);
        return jit_vplain(j, h) ? jit_vgetf(j, LEN(14), h, S(0), S(1), get_u32(ip + 2), op == RV_GETFT) : J_NOT;
    case RV_GETEL: case RV_GETELT: case RV_GETELK: case RV_GETELKT:
        h = jit_vof(j, S(1));
        if (h < 0 || jit_vkind_of(j, h)->type != V_ARRAY)
            return J_NOT;
        a = op == RV_GETELK || op == RV_GETELKT ? jopk(j, ip[2]) : jop(j, (int8_t)ip[2]);
        return jit_vgetel(j, LEN(3), h, S(0), S(1), &a, op == RV_GETELT || op == RV_GETELKT);
    case RV_DSTART:
        h = jit_vof(j, S(0) - 1);
        return h >= 0 && jit_vkind_of(j, h)->type == V_ARRAY ? jit_vdstart(j, LEN(1), S(0) - 1) : J_NOT;
    case RV_DNEXT: case RV_W_FOR_OF_NEXT:
        n = S(0) - 3 - ip[1];
        h = jit_vof(j, n);
        return h >= 0 ? jit_vdnext(j, LEN(2), h, S(0), n, op == RV_W_FOR_OF_NEXT) : J_NOT;
    case RV_W_ITERATOR_CLOSE:
        n = S(0) - 3;
        return jit_vof(j, n) >= 0 ? jit_vclose(j, LEN(1), n) : J_NOT;
    case RV_PUTF:
        h = jit_vof(j, S(0));
        b = ip[2] & RV_PUT_VAL_K ? jopk(j, ip[1]) : jop(j, (int8_t)ip[1]);
        return jit_vplain(j, h) ? jit_vputf(j, LEN(31), h, S(0), get_u32(ip + 3), &b, TRUE) : J_NOT;
    case RV_DEFF: case RV_DEFFK:
        h = jit_vof(j, S(0));
        b = op == RV_DEFFK ? jopk(j, ip[1]) : jop(j, (int8_t)ip[1]);
        return jit_vplain(j, h) ? jit_vputf(j, LEN(6), h, S(0), get_u32(ip + 2), &b, FALSE) : J_NOT;
    case RV_INSTOF:
        h = jit_vof(j, S(1));
        return jit_vplain(j, h) ? jit_vinstof(j, LEN(3), h, S(0), S(1), S(2)) : J_NOT;
    case RV_TYPEIS: case RV_JTYPEF: case RV_JTYPET:
        n = op == RV_TYPEIS;
        h = jit_vof(j, S(n));
        if (h < 0)
            return J_NOT;
        c.val = get_u32(ip + n + 1) == (jit_vkind_of(j, h)->type == V_FUNC ? JS_ATOM_function : JS_ATOM_object);
        jit_consume(j, S(n));
        if (n) {
            jit_setbool(j, S(0), c, 0);
            return LEN(6);
        }
        return jit_branch(j, c, op == RV_JTYPET, LEN(7) + (int16_t)get_u16(ip + 5), LEN(7));
    case RV_EQ ... RV_SNEK:
        n = op - RV_LT;
        neg = n >> 1 & 1;
        a = jop(j, (int8_t)ip[1]);
        b = n & 1 ? jopk(j, ip[2]) : jop(j, (int8_t)ip[2]);
        if (jit_vof(j, a.i) < 0 && (b.k || jit_vof(j, b.i) < 0))
            return J_NOT;
        c.val = jit_vsame(j, &a, &b, n >= 12);
        if (c.val < 0)
            return J_NOT;
        jit_consume(j, a.i);
        if (!b.k)
            jit_consume(j, b.i);
        jit_setbool(j, S(0), c, neg);
        return LEN(3);
    case RV_JEQF ... RV_JSEQKT:
        n = op - RV_JLTF;
        a = jop(j, (int8_t)ip[0]);
        b = n >> 1 & 1 ? jopk(j, ip[1]) : jop(j, (int8_t)ip[1]);
        if (jit_vof(j, a.i) < 0 && (b.k || jit_vof(j, b.i) < 0))
            return J_NOT;
        c.val = jit_vsame(j, &a, &b, op >= RV_JSEQF);
        if (c.val < 0)
            return J_NOT;
        jit_consume(j, a.i);
        if (!b.k)
            jit_consume(j, b.i);
        return jit_branch(j, c, n & 1, LEN(4) + (int16_t)get_u16(ip + 2), LEN(4));
    }
    return J_NOT;
}

/* Before the instruction at pc is done in the usual way: what it needs real objects for is made. */
static int jit_vfunc(Jit *j, int i);
/* ARGLEN and ARGGET of an arguments object or a rest array that is not made, in slot a: whether jit_argget and
   the length need nothing of the frame, so that the arguments can be objects that are not made. ki: the slot of
   the key, or -1. */
static BOOL jit_vargs(Jit *j, int a, int ki)
{
    const JV *k = ki < 0 ? NULL : &j->v[jroot(j, ki)];
    int n = jit_argc(j);
    if (n < 0 || n > 64 || j->v[jroot(j, a)].type != T_UNDEF)
        return FALSE;
    if (j->f->rf->lazy_rest)
        n -= j->f->rf->lazy_first;
    return !k || (k->kind == K_IMM && k->type == T_INT && (int32_t)k->x >= 0 && (int32_t)k->x < n);
}
static void jit_vprep(Jit *j, uint32_t pc)
{
    const uint8_t *ip = j->f->ops + pc + 1;
    const JSValue *h;
    int op = ip[-1], i, w, n;
    switch (op) {
    /* moves, jumps and returns, and what has no operands */
    case RV_MOV: case RV_MOVL: case RV_SETL: case RV_MOVT: case RV_TMOV: case RV_LOADK: case RV_LOADKL:
    case RV_LOADKR: case RV_LOADKRL: case RV_LOADKW: case RV_MOVW: case RV_SETLW: case RV_CHKLW: case RV_SETUNI:
    case RV_GOTO: case RV_JMPW: case RV_POLL: case RV_FREE: case RV_CLINIT: case RV_CHKCTOR: case RV_THISC:
    case RV_CRES: case RV_GETLC: case RV_GETLCT: case RV_PUTLC: case RV_PUTLCI: case RV_INITCTOR: case RV_GETVR: case RV_GETVRL: case RV_GETVAR:
    case RV_GETVARU: case RV_GETVRC: case RV_OBJ: case RV_W_OBJECT_LIT:
    case RV_W_ARRAY_FROM: case RV_NEW: case RV_CALLMA: case RV_ARGS:
    case RV_JF: case RV_JT: case RV_JFN: case RV_JTN: case RV_JFND: case RV_JTND: case RV_LNOT: case RV_JISF:
    case RV_JIST: case RV_ISX: case RV_RET: case RV_RETL: case RV_RETK: case RV_RETU:
    case RV_RETCT ... RV_RETCU: case RV_RETN ... RV_OP_COUNT - 1:
        return;
    /* a function of the program can go on here, and one of the engine gets real objects */
    case RV_CALL: case RV_CALLM: case RV_CALLD: case RV_CALLMD: case RV_CALLML: case RV_CALLMLD: case RV_CALLS:
    case RV_CALLSD:
        n = op == RV_CALLML || op == RV_CALLMLD;
        w = S(n);
        if (jit_vfunc(j, w) >= 0)
            return;
        h = jhint(j, w);
        if (h && JS_VALUE_GET_TAG(*h) == JS_TAG_OBJECT &&
            (JS_VALUE_GET_OBJ(*h)->class_id == JS_CLASS_BYTECODE_FUNCTION ||
             (op != RV_CALL && op != RV_CALLD && JS_VALUE_GET_OBJ(*h)->class_id == JS_CLASS_C_FUNCTION &&
              jit_hosted_kind(JS_VALUE_GET_OBJ(*h), ip[n + 1]) >= 0)))
            return;
        for (i = w - 1; i <= w + ip[n + 1]; i++)
            jit_vreal(j, i);
        if (n)
            jit_vreal(j, S(0));
        for (i = 0; (op == RV_CALLS || op == RV_CALLSD) && i < ip[2]; i++)
            jit_vreal(j, S(3 + i));
        return;
    /* d a b */
    case RV_ADD: case RV_ADDL: case RV_SUB: case RV_SUBL: case RV_MUL: case RV_DIV: case RV_MOD: case RV_AND:
    case RV_OR: case RV_XOR: case RV_SHL: case RV_SAR: case RV_SHR: case RV_POW: case RV_LT: case RV_LTE: case RV_GT:
    case RV_GTE: case RV_EQ: case RV_NE: case RV_SEQ: case RV_SNE: case RV_GETEL: case RV_GETELT: case RV_GETEL3:
    case RV_INSTOF: case RV_IN:
        jit_vreal(j, S(2));
        jit_vreal(j, S(1));
        return;
    case RV_KADD: case RV_KSUB: case RV_KSHL: case RV_INK:
        jit_vreal(j, S(2));
        return;
    case RV_ADDK: case RV_ADDKL: case RV_SUBK: case RV_SUBKL: case RV_MULK: case RV_DIVK: case RV_MODK: case RV_ANDK:
    case RV_ORK: case RV_XORK: case RV_SHLK: case RV_SARK: case RV_SHRK: case RV_POWK: case RV_LTK: case RV_LTEK:
    case RV_GTK: case RV_GTEK: case RV_EQK: case RV_NEK: case RV_SEQK: case RV_SNEK: case RV_GETELK: case RV_GETELKT:
    case RV_NOT: case RV_NEG: case RV_PLUS: case RV_INC: case RV_DEC: case RV_POSTINC: case RV_POSTDEC: case RV_TYPEOF:
    case RV_TYPEIS: case RV_TOPK: case RV_GETF: case RV_GETFL: case RV_GETFT:
        jit_vreal(j, S(1));
        return;
    case RV_ADDLOC: case RV_ADDVR: case RV_ADDVRC: case RV_DEFF:
        jit_vreal(j, S(1));
        /* fall through */
    case RV_ADDLOCK: case RV_DEFFK: case RV_JTYPEF: case RV_JTYPET: case RV_PUTVR: case RV_SETVR: case RV_PUTVAR:
    case RV_PUTVARI: case RV_PUTVRC: case RV_CASES:
        jit_vreal(j, S(0));
        return;
    case RV_JLTF ... RV_JSEQKT:
        if (!((op - RV_JLTF) >> 1 & 1))
            jit_vreal(j, S(1));
        jit_vreal(j, S(0));
        return;
    case RV_PUTF:
        if (!(ip[2] & RV_PUT_VAL_K))
            jit_vreal(j, S(1));
        jit_vreal(j, S(0));
        return;
    case RV_PUTEL:
        for (i = 0; i < 3; i++)
            jit_vreal(j, S(i));
        return;
    case RV_ARGLEN: case RV_ARGGET:
        if (!jit_vargs(j, S(1), op == RV_ARGGET ? S(2) : -1))
            jit_vall(j);
        return;
    /* the array is made, and the record with the value */
    case RV_DSTART:
        jit_vreal(j, S(0) - 1);
        return;
    case RV_DNEXT: case RV_W_FOR_OF_NEXT:
        jit_vreal(j, S(0) - 3 - ip[1]);
        return;
    case RV_W_ITERATOR_CLOSE:
        jit_vreal(j, S(0) - 3);
        return;
    case RV_OLD:
        if (ip[2] == OP_special_object || ip[2] == OP_get_super)
            return;
        /* fall through */
    default:
        jit_vall(j);
    }
#undef S
#undef LEN
}

/* An instruction that knows nothing of its operand although it is compiled with the values of now: that is not made
   yet, or was not. The ones in temps are made, or else all. FALSE when there are none. */
static BOOL jit_vlater(Jit *j)
{
    int i;
    if (j->vmade || j->nv <= 1)
        return j->vmade;
    for (i = j->base + RV_HDR; i < j->total; i++)
        jit_vreal(j, i);
    if (!j->vmade)
        jit_vall(j);
    return j->vmade;
}

/* ---- leaving the code ---- */

/* Before jit_to_loop leaves the code: the objects that are not made are, in C. made has them, and each is given
   back once all slots have their own references. */
static JSValue jit_vvalue(Jit *j, JSValue *F, int f, JSValue *made, int *n);
static void jit_vbuild_vars(Jit *j, JSValue *F, int h, JSObject *p, JSValue *made, int *n);
static JSValue jit_vbuild(Jit *j, JSValue *F, int h, JSValue *made, int *n)
{
    const JVKind *k = jit_vkind_of(j, h);
    JSObject *p;
    JSValue *to;
    int i;
    for (i = 0; i < *n; i++) {
        if (JS_VALUE_GET_INT(made[2 * i]) == h)
            return made[2 * i + 1];
    }
    for (i = h + 1; i <= h + k->n; i++) {
        if (j->v[i].kind == K_VIRT)
            jit_vbuild(j, F, j->v[i].x, made, n);
    }
    p = jl_vnew(k, 0, j->ctx);
    if (k->type == V_FUNC)
        jit_vbuild_vars(j, F, h, p, made, n);
    to = k->type == V_ARRAY ? p->u.array.u.values : (JSValue *)p->prop;
    for (i = 0; i < k->n && k->type != V_FUNC; i++)
        to[i] = jit_vvalue(j, F, h + 1 + i, made, n);
    made[2 * *n] = JS_MKVAL(JS_TAG_INT, h);
    return made[2 * (*n)++ + 1] = JS_MKPTR(JS_TAG_OBJECT, p);
}
static void jit_vleave(Jit *j, JSValue *F)
{
    JSValue made[2 * JIT_VSLOTS];
    int i, n = 0, lazy[JIT_LEVELS + 1], nlazy = 0;
    size_t gc = j->rt->malloc_gc_threshold;
    JFunc *f;
    for (f = j->f; f; f = f->up) {
        if (jit_lazy(j, f)) {
            if (jit_vof(j, f->lo) >= 0)
                lazy[nlazy++] = f->lo; /* not made yet */
            i = f->lo + f->rf->fofs - j->base;
            if (j->v[f->lo].flags & JF_DIRTY || j->v[f->lo].kind == K_ALIAS)
                F[SLOT(f->lo)] = jit_actual(j, F, f->lo);
            jl_clinit(F + i, (uintptr_t)f->rf, j->ctx);
            j->v[jit_lazy_slot(f)] = (JV){ 0 };
        }
    }
    if (j->nv <= 1)
        return;
    /* no collection: not every value has its reference yet */
    j->rt->malloc_gc_threshold = (size_t)-1;
    for (i = 0; i < j->total; i++) {
        if (j->v[i].kind == K_VIRT)
            jit_vbuild(j, F, j->v[i].x, made, &n);
    }
    for (i = 0; i < j->total; i++) {
        if (j->v[i].kind == K_ALIAS && j->v[i].x >= JIT_SLOTS) {
            JV *f = &j->v[j->v[i].x];
            F[SLOT(i)] = JS_DupValueRT(j->rt, f->kind == K_VIRT ? jit_vbuild(j, F, f->x, made, &n) :
                                       jit_actual(j, F, j->v[i].x));
            j->v[i] = (JV){ 0 };
        }
    }
    for (i = 0; i < j->total; i++) {
        if (j->v[i].kind == K_VIRT) {
            F[SLOT(i)] = JS_DupValueRT(j->rt, jit_vbuild(j, F, j->v[i].x, made, &n));
            j->v[i] = (JV){ .type = T_OBJ };
        }
    }
    for (i = 0; i < nlazy; i++) {
        for (f = j->f; f->lo != lazy[i]; f = f->up)
            ;
        /* the slot can be a copy of a local of the caller, which is stored only later */
        RV_SF(F + f->lo + f->rf->fofs - j->base)->cur_func = F[SLOT(jroot(j, f->lo))];
    }
    /* fields of an object that no slot has, which has gone with its last one */
    for (i = JIT_SLOTS + 1; i < JIT_SLOTS + j->nv; i++) {
        if (j->v[i].kind == K_HEAD)
            jit_vbuild(j, F, i, made, &n);
    }
    j->rt->malloc_gc_threshold = gc;
    for (i = 0; i < n; i++)
        made[i] = made[2 * i + 1];
    j->nv = 0;
    /* given back by jit_to_loop, when all others have their references */
    memcpy(j->vleft, made, n * sizeof(made[0]));
    j->nvleft = n;
}

/* Adds of strings in machine code: templates and chains of +. Included by regvm-jit-ops.h.

   `a${i}b${x}` and "a" + i + "b" + x are adds from the left, and nobody sees the strings between. The first add
   that makes a string leaves room for what comes after it, and the others write at its end. An add still comes
   before the code of the next part runs, so the order of everything that a script can see stays as it is. */

/* the number of characters of v */
static force_inline uint32_t jl_int_len(int32_t v)
{
    uint32_t u = v < 0 ? -(uint32_t)v : v, n = 1 + (v < 0);
    for (; u >= 10000; u /= 10000)
        n += 4;
    return n + (u >= 10) + (u >= 100) + (u >= 1000);
}

#define P1(a, b) { '0' + (a), '0' + (b) }
#define P10(a) P1(a, 0), P1(a, 1), P1(a, 2), P1(a, 3), P1(a, 4), P1(a, 5), P1(a, 6), P1(a, 7), P1(a, 8), P1(a, 9)
static const uint8_t jl_pairs[100][2] = {
    P10(0), P10(1), P10(2), P10(3), P10(4), P10(5), P10(6), P10(7), P10(8), P10(9)
};
#undef P10
#undef P1

/* v, which has n characters, at d */
static force_inline void jl_digits(uint8_t *d, int32_t v, uint32_t n)
{
    uint32_t u = v < 0 ? -(uint32_t)v : v;
    if (v < 0)
        *d = '-';
    d += n;
    for (; u >= 100; u /= 100)
        memcpy(d -= 2, jl_pairs[u % 100], 2);
    if (u >= 10)
        memcpy(d - 2, jl_pairs[u], 2);
    else
        d[-1] = '0' + u;
}

/* An int as a string, in a block of the caller */
typedef union JNumStr { JSString s; uint8_t room[sizeof(JSString) + 16]; } JNumStr;
static const JSString *jl_int(JNumStr *b, int32_t v)
{
    b->s.is_wide_char = 0;
    b->s.len = jl_int_len(v);
    jl_digits(b->s.u.str8, v, b->s.len);
    return &b->s;
}

/* How long a string of 8 bits can get in its block: JSString.hash_next has it after the first part that was
   added, for jit_append_str. 0 for a string that must not change, or that others have. */
#define JL_ROOM_MAX (UINT32_MAX >> JS_CUTS_BITS)
static force_inline uint32_t jl_room(JSContext *ctx, JSString *a)
{
    size_t n;
    if (js_rc(a)->ref_count != 1 || js_string_fixed(a) || a->is_wide_char)
        return 0;
    if (a->hash_next >> JS_CUTS_BITS)
        return a->hash_next >> JS_CUTS_BITS;
    n = js_malloc_usable_size(ctx, a) - sizeof(*a) - 1;
    n = min_int64(n, JS_STRING_LEN_MAX);
    if (n <= JL_ROOM_MAX)
        a->hash_next |= n << JS_CUTS_BITS;
    return n;
}

/* whether a string of narrow characters that nobody else has can get n more in its place */
static force_inline BOOL jl_fits(JSContext *ctx, JSString *a, uint32_t n)
{
    return (uint64_t)a->len + n <= jl_room(ctx, a);
}

/* the new length of a string that fits */
static force_inline void jl_grown(JSString *a, uint32_t len)
{
    a->len = len;
    a->u.str8[len] = '\0';
}

/* a new string of len narrow characters with room for more, or NULL without an exception */
static force_inline JSString *jl_string(JSContext *ctx, uint32_t len, uint32_t room)
{
    JSString *p;
    if (jit_fault())
        return NULL;
    p = js_alloc_string_room(ctx->rt, len, room, 0);
    if (p) {
        p->u.str8[len] = '\0';
        if (room && len + room <= JL_ROOM_MAX)
            p->hash_next = (len + room) << JS_CUTS_BITS;
    }
    return p;
}

/* The flat string of a and b, or NULL when JS_ConcatString would make a rope, or there is no memory.
   own: a reference of a is for this, which a grows in its place with when it is the only one. It is
   still there after NULL. room: how much more is added soon. */
static force_inline JSString *jl_add(JSString *a, const JSString *b, JSContext *ctx, BOOL own, uint32_t room)
{
    BOOL old = ctx->rt->in_out_of_memory, only = own && js_rc(a)->ref_count == 1;
    uint32_t la = a->len, lb = b->len;
    JSString *p;
    JSValue v;
    if (lb > JS_STRING_ROPE_SHORT_LEN)
        return NULL;
    if (own && !b->is_wide_char && jl_fits(ctx, a, lb)) {
        js_bytes(a->u.str8 + la, b->u.str8, lb);
        jl_grown(a, la + lb);
        return a;
    }
    if (own && js_concat_string_in_place(ctx, a, JS_MKPTR(JS_TAG_STRING, (void *)b), 1))
        return a;
    if (lb > JS_STRING_LEN_MAX - la)
        return NULL;
    /* It grows more than once, so it will again. */
    if (only)
        room = max_uint32(room, max_uint32(la / 2, 40));
    else if (la > JS_STRING_ROPE_SHORT2_LEN)
        return NULL;
    room = min_uint32(room, JS_STRING_LEN_MAX - la - lb);
    if (!a->is_wide_char && !b->is_wide_char) {
        p = jl_string(ctx, la + lb, room);
        if (!p)
            return NULL;
        js_bytes(p->u.str8, a->u.str8, la);
        js_bytes(p->u.str8 + la, b->u.str8, lb);
    } else {
        if (jit_fault())
            return NULL;
        ctx->rt->in_out_of_memory = TRUE;
        v = js_concat_string_copy(ctx, a, b, room);
        ctx->rt->in_out_of_memory = old;
        if (JS_IsException(v))
            return NULL;
        p = JS_VALUE_GET_STRING(v);
    }
    if (own)
        JS_FreeValueRT(ctx->rt, JS_MKPTR(JS_TAG_STRING, a));
    return p;
}
static JSString *jl_add_ss(JSString *a, JSString *b, JSContext *ctx, uint32_t room)
{
    JSString *p = !a->len ? b : !b->len ? a : NULL;
    if (!p)
        return jl_add(a, b, ctx, FALSE, room);
    js_rc(p)->ref_count++;
    return p;
}
static JSString *jl_add_si(JSString *a, int32_t b, JSContext *ctx, uint32_t room)
{
    uint32_t la = a->len, n = jl_int_len(b);
    JSString *p;
    JNumStr s;
    if (a->is_wide_char || la > JS_STRING_ROPE_SHORT2_LEN)
        return jl_add(a, jl_int(&s, b), ctx, FALSE, room);
    p = jl_string(ctx, la + n, room);
    if (p) {
        js_bytes(p->u.str8, a->u.str8, la);
        jl_digits(p->u.str8 + la, b, n);
    }
    return p;
}
static JSString *jl_add_is(int32_t a, JSString *b, JSContext *ctx, uint32_t room)
{
    uint32_t lb = b->len, n = jl_int_len(a);
    JSString *p;
    JNumStr s;
    if (b->is_wide_char || lb > JS_STRING_ROPE_SHORT_LEN)
        return jl_add((JSString *)jl_int(&s, a), b, ctx, FALSE, room);
    p = jl_string(ctx, n + lb, room);
    if (p) {
        jl_digits(p->u.str8, a, n);
        js_bytes(p->u.str8 + n, b->u.str8, lb);
    }
    return p;
}
static JSString *jl_append_s(JSString *a, JSString *b, JSContext *ctx, uint32_t room)
{
    return jl_add(a, b, ctx, TRUE, room);
}
static JSString *jl_append_i(JSString *a, int32_t b, JSContext *ctx, uint32_t room)
{
    uint32_t la = a->len, n = jl_int_len(b);
    JNumStr s;
    if (!jl_fits(ctx, a, n))
        return jl_add(a, jl_int(&s, b), ctx, TRUE, room);
    jl_digits(a->u.str8 + la, b, n);
    jl_grown(a, la + n);
    return a;
}

/* the longest string that is added with one load and store */
#define JSTR_ADD 16

/* the characters of the ints below 1000, and in the highest byte how many they are */
#define N1(a, b, c) ((a) ? ('0' + (a)) | ('0' + (b)) << 8 | ('0' + (c)) << 16 | 3 << 24 : \
                     (b) ? ('0' + (b)) | ('0' + (c)) << 8 | 2 << 24 : ('0' + (c)) | 1 << 24)
#define N10(a, b) N1(a, b, 0), N1(a, b, 1), N1(a, b, 2), N1(a, b, 3), N1(a, b, 4), \
                  N1(a, b, 5), N1(a, b, 6), N1(a, b, 7), N1(a, b, 8), N1(a, b, 9)
#define N100(a) N10(a, 0), N10(a, 1), N10(a, 2), N10(a, 3), N10(a, 4), N10(a, 5), N10(a, 6), N10(a, 7), \
                N10(a, 8), N10(a, 9)
#define JSTR_INTS 1000
static const uint32_t jl_ints[JSTR_INTS] = { N100(0), N100(1), N100(2), N100(3), N100(4), N100(5), N100(6), N100(7),
                                             N100(8), N100(9) };
#undef N100
#undef N10
#undef N1

/* A part of a string that machine code writes: a constant p, or a string or a small int in the register g. The
   checks that it is short go to the code c. */
typedef struct JPart { const JSString *p; int g; BOOL num; } JPart;
static BOOL jit_part(Jit *j, JOp *o, JPart *s)
{
    *s = (JPart){ .g = -1, .num = o->t == T_INT };
    if (!s->num)
        s->p = o->k ? JS_VALUE_GET_STRING(*o->k) : jit_constant_of(j, o->i);
    return !s->p || (!s->p->is_wide_char && s->p->len <= JSTR_ADD);
}
static void jit_part_check(Jit *j, const JPart *s, int c)
{
    if (s->p)
        return;
    if (s->num) {
        e_alui(j, 0, X_CMP, s->g, JSTR_INTS);
        jit_jcc(j, CC_AE, c);
    } else {
        e_alumi(j, 0, X_CMP, s->g, -1, 0, JSTR_ADD);
        jit_jcc(j, CC_A, c);
    }
}
/* Writes the part at the character in the register JR_X, or at 0 when first, of the string r: words of four
   characters, or sixteen at once. JR_X is where it ends then. t is another register. */
static void jit_part_write(Jit *j, const JPart *s, int r, BOOL first, int t)
{
    int at = offsetof(JSString, u), index = first ? -1 : JR_X;
    uint32_t i, v;
    if (s->p) {
        for (i = 0; i < s->p->len; i += 4) {
            v = 0;
            memcpy(&v, s->p->u.str8 + i, min_uint32(4, s->p->len - i));
            e_stim(j, 0, r, index, at + i, v);
        }
        if (first)
            e_movi(j, JR_X, s->p->len);
        else
            e_alui(j, 0, X_ADD, JR_X, s->p->len);
        return;
    }
    if (s->num) {
        e_index(j, JR_Y, s->g, 2);
        e_ptr(j, t, jl_ints);
        e_load_num(j, E_S32, t, t, JR_Y);
        if (first) {
            e_store(j, 0, t, r, at);
        } else {
            e_lea(j, 1, JR_Y, r, at);
            e_store_num(j, E_S32, t, JR_Y, JR_X);
        }
        e_shift(j, X_SHR, t, 24);
    } else {
        /* what is behind the block of it can be read too: the heap does not end there */
        e_movups_load(j, 0, s->g, -1, at);
        e_movups_store(j, 0, r, index, at);
        e_load(j, 0, t, s->g, 0);
    }
    if (first)
        e_mov(j, 0, JR_X, t);
    else
        e_alu(j, 0, X_ADD, JR_X, t);
}
/* how many characters the part can have that is written */
static uint32_t jit_part_most(const JPart *s) { return s->p ? s->p->len : s->num ? 3 : JSTR_ADD; }

/* What jit_new_str does not do. most: how long the string can get in the blocks that the machine code takes, so that
   the free blocks of that size are not used up by it. */
static force_inline uint32_t jl_more(uint32_t most, uint32_t len) { return most > len ? most - len : most; }
static JSString *jl_new_ss(JSString *a, JSString *b, JSContext *ctx, uint32_t most)
{
    return jl_add_ss(a, b, ctx, jl_more(most, a->len + b->len));
}
static JSString *jl_new_si(JSString *a, int32_t b, JSContext *ctx, uint32_t most)
{
    return jl_add_si(a, b, ctx, jl_more(most, a->len + jl_int_len(b)));
}
static JSString *jl_new_is(int32_t a, JSString *b, JSContext *ctx, uint32_t most)
{
    return jl_add_is(a, b, ctx, jl_more(most, b->len + jl_int_len(a)));
}
static JSString *jl_new_sr(JSString *b, JSString *a, JSContext *ctx, uint32_t most) { return jl_new_ss(a, b, ctx, most); }
static JSString *jl_new_ir(int32_t b, JSString *a, JSContext *ctx, uint32_t most) { return jl_new_si(a, b, ctx, most); }

/* A new string in r of the parts a and b, in a block of the front cache: jl_new_ss and the others do what does not
   fit here. FALSE when that is no gain: nothing is done then. */
static BOOL jit_new_str(Jit *j, JOp *a, JOp *b, int *pr, uint32_t room)
{
#define AT(field) ((int32_t)offsetof(JSRuntime, field))
    JPart s[2];
    uint32_t most, size;
    int c, r, t, idx;
    if (!jit_part(j, a, &s[0]) || !jit_part(j, b, &s[1]) || (s[0].p && s[1].p))
        return FALSE;
    /* a string that stays as it is has no more memory than it needs */
    if (!room && !(s[0].p && s[1].num) && !(s[0].num && s[1].p))
        return FALSE;
    most = jit_part_most(&s[0]) + jit_part_most(&s[1]) + room;
    /* and the bytes that are written over the end */
    size = sizeof(JSString) + most + 4;
    if (size > JS_OBJ_INLINE_MAX_SIZE || JS_MALLOC_LARGE_BLOCKS_ONLY)
        return FALSE;
    if (!s[0].p)
        s[0].g = jop_g(j, a);
    if (!s[1].p)
        s[1].g = jop_g(j, b);
    *pr = r = jit_galloc(j);
    t = jit_galloc(j);
    if (s[0].p)
        c = jit_cold_leaf(j, s[1].num ? (const void *)jl_new_ir : (const void *)jl_new_sr, s[1].g, -1,
                          (uintptr_t)s[0].p, r, most + 3);
    else
        c = jit_cold_leaf(j, s[0].num ? (const void *)jl_new_is : s[1].num ? (const void *)jl_new_si :
                          (const void *)jl_new_ss, s[0].g, s[1].g, (uintptr_t)s[1].p, r, most + 3);
    jit_part_check(j, &s[0], c);
    jit_part_check(j, &s[1], c);
    idx = js_front_index[(size + (JS_MALLOC_ALIGN - 1)) / JS_MALLOC_ALIGN];
    e_load(j, 1, r, JR_RT, FRONT(idx, head));
    e_alu(j, 1, X_TEST, r, r);
    jit_jcc(j, CC_E, c);
    jit_front_take(j, idx, r);
    e_stim(j, 0, r, -1, -4, 1);
    e_stim(j, 1, r, -1, offsetof(JSString, hash_next), room ? (most + 3) << JS_CUTS_BITS : 0);
    jit_part_write(j, &s[0], r, TRUE, t);
    jit_part_write(j, &s[1], r, FALSE, t);
    e_stim(j, 0, r, JR_X, offsetof(JSString, u), 0);
    e_store(j, 1, JR_X, r, 0);
    j->cold[c].back = j->p - j->buf;
    return TRUE;
#undef AT
}

/* How many characters more the string gets that the add before end makes, about: the adds that follow it with
   no jump between, where a part that is not known counts for 8. */
static uint32_t jit_add_room(Jit *j, uint32_t end)
{
    const RVFunc *rf = j->f->rf;
    const JSFunctionBytecode *b = rf->b;
    const RVPcMask *m = rv_pc_find(rf, end);
    const uint8_t *p, *last = NULL;
    uint32_t room = 0, some = 0;
    int depth = 1, n;
    if (!m || m->old < 0 || b->byte_code_buf[m->old] != OP_add)
        return 0;
    p = b->byte_code_buf + m->old + 1;
    for (n = 0; n < 60 && p < b->byte_code_buf + b->byte_code_len && room < 4096; n++) {
        const JSOpCode *info = &short_opcode_info(p[0]);
        int pop = info->n_pop;
        switch (info->fmt) {
        case OP_FMT_npop: case OP_FMT_npop_u16:
            pop += get_u16(p + 1);
            break;
        case OP_FMT_npopx:
            pop += p[0] - OP_call0;
            break;
        case OP_FMT_label8: case OP_FMT_label16: case OP_FMT_label: case OP_FMT_label_u16:
        case OP_FMT_atom_label_u8: case OP_FMT_atom_label_u16:
            return room + some;
        }
        if (p[0] == OP_add && depth == 2) {
            uint32_t len = 8;
            JSValue v = JS_UNDEFINED;
            if (last[0] == OP_push_atom_value && !__JS_AtomIsTaggedInt(get_u32(last + 1)))
                v = JS_MKPTR(JS_TAG_STRING, j->ctx->rt->atom_array[get_u32(last + 1)]);
            else if (last[0] == OP_push_const8)
                v = b->cpool[last[1]];
            else if (last[0] == OP_push_const)
                v = b->cpool[get_u32(last + 1)];
            if (JS_VALUE_GET_TAG(v) == JS_TAG_STRING)
                len = JS_VALUE_GET_STRING(v)->len;
            else
                some = JSTR_ADD + 4;
            room += min_uint32(len, 4096);
        } else if (depth - pop < 1) {
            break;
        }
        depth += info->n_push - pop;
        last = p;
        p += info->size;
    }
    return room + some;
}

/* Adds the string or the int b to the string in the register x, as jl_append_s and jl_append_i, which do it out of
   the way when b is not short, or x has no room or is not only ours. r gets the result, or NULL. */
static void jit_append_str(Jit *j, int x, JOp *b, int r, uint32_t room)
{
    const JSString *p = b->t != T_STR ? NULL : b->k ? JS_VALUE_GET_STRING(*b->k) : jit_constant_of(j, b->i);
    const void *fn = b->t == T_INT ? (const void *)jl_append_i : (const void *)jl_append_s;
    JPart s = { .num = b->t == T_INT };
    uint32_t i, v, n = p ? p->len : 0, all = (n + 4) & ~3;
    int y = p ? -1 : jop_g(j, b), c, at = offsetof(JSString, u);
    if (p && (p->is_wide_char || n > JSTR_ADD)) {
        jit_leaf4(j, fn, x, y, (uintptr_t)p, r, room);
        return;
    }
    c = jit_cold_leaf(j, fn, x, y, (uintptr_t)p, r, room);
    s.g = y;
    if (!p)
        jit_part_check(j, &s, c);
    e_alumi(j, 0, X_CMP, x, -1, -4, 1);
    jit_jcc(j, CC_NE, c);
    /* both words: a string that must not change, or a wide one, is a larger number */
    e_load(j, 1, JR_X, x, 0);
    e_alui(j, 1, X_CMP, JR_X, JS_STRING_LEN_MAX);
    jit_jcc(j, CC_A, c);
    e_load(j, 0, JR_Y, x, offsetof(JSString, hash_next));
    e_shift(j, X_SHR, JR_Y, JS_CUTS_BITS);
    e_alu(j, 0, X_SUB, JR_Y, JR_X);
    /* the characters and a 0 are written as words of four, the last of them over the end */
    if (p) {
        e_alui(j, 0, X_CMP, JR_Y, all - 1);
        jit_jcc(j, CC_L, c);
        for (i = 0; i < all; i += 4) {
            v = 0;
            memcpy(&v, p->u.str8 + i, min_uint32(4, n - i));
            e_stim(j, 0, x, JR_X, at + i, v);
        }
        e_alui(j, 0, X_ADD, JR_X, n);
    } else {
        /* and the 0 */
        e_alui(j, 0, X_CMP, JR_Y, jit_part_most(&s) + 3);
        jit_jcc(j, CC_L, c);
        jit_part_write(j, &s, x, FALSE, r);
        e_stim(j, 0, x, JR_X, at, 0);
    }
    e_store(j, 1, JR_X, x, 0);
    e_mov(j, 1, r, x);
    j->cold[c].back = j->p - j->buf;
}

/* a + b, where one is a flat string and the other too or an int. FALSE: a helper does it. */
static BOOL jit_add_str(Jit *j, uint32_t end, int d, JOp *a, JOp *b)
{
    const JSValue *ha = jop_hint(j, a), *hb = jop_hint(j, b);
    BOOL into = a->i == d && !IS_TEMP(d), own;
    int x, y, r;
    if (!((a->t == T_STR && (b->t == T_STR || b->t == T_INT)) || (a->t == T_INT && b->t == T_STR)) ||
        j->depth >= jit_guesses(j))
        return FALSE;
    own = a->t == T_STR && a->i >= 0 && a->i != b->i && (into || jit_owns(j, a->i));
    /* The value to go by can be another string, as the one that this is a part of: the first version just tries. */
    if (j->depth && ((b->t == T_STR && hb && JS_VALUE_GET_STRING(*hb)->len > JS_STRING_ROPE_SHORT_LEN) ||
                     (a->t == T_STR && ha && !into && JS_VALUE_GET_STRING(*ha)->len > JS_STRING_ROPE_SHORT2_LEN)))
        return FALSE;
    if (own) {
        /* every other holder has a reference that counts then */
        jit_unalias(j, a->i);
        jit_unlend1(j, a->i);
        jit_settle(j);
    }
    if (own) {
        x = jop_g(j, a);
        r = jit_galloc(j);
        jit_append_str(j, x, b, r, jit_add_room(j, end));
    } else if (!jit_new_str(j, a, b, &r, jit_add_room(j, end))) {
        x = jop_g(j, a);
        y = jop_g(j, b);
        r = jit_galloc(j);
        jit_leaf4(j, a->t == T_INT ? (const void *)jl_add_is : b->t == T_INT ? (const void *)jl_add_si :
                  (const void *)jl_add_ss, x, y, 0, r, jit_add_room(j, end));
    }
    e_alu(j, 1, X_TEST, r, r);
    jit_jcc(j, CC_E, jit_fail(j));
    if (own) {
        /* its reference is gone */
        jit_drop(j, a->i);
        if (into)
            j->v[d].type = T_UNDEF;
        if (b->i >= 0)
            jit_consume(j, b->i);
        jit_assign(j, d, (JV){ .type = T_STR, .kind = K_REG, .reg = r }, NULL);
    } else {
        jit_result(j, d, a, b, (JV){ .type = T_STR, .kind = K_REG, .reg = r }, NULL);
    }
    return TRUE;
}

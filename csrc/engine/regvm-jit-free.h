/* regvm-jit-free.h: the free of a value in machine code, without C for plain objects, arrays, strings and
   closures.

   All pieces share one routine, Jit.t_free. It gets a value with no references left, its pointer in JR_X
   and its tag in JR_Y, and changes only these and the double registers 0 and 1. It does what
   free_plain_object in quickjs.c does. What an object holds and nothing else does waits on the machine
   stack, as pointer and tag, so that a long list takes no more stack than a short one. When several wait,
   4 or 8 are taken at once and what they will read is fetched ahead: old values are mostly not in the cache
   of the CPU, and then the reads do not wait for each other. */

typedef typeof(((JSMallocContext *)0)->front[0]) JFront;
_Static_assert(sizeof(JFront) == 16, "jit_free_give");

/* how many values can wait before the next object is freed in C, and the elements of the longest array */
#define JIT_FREE_WAIT 200
/* the most that are taken at once, and where they are above what waits: after the five saved registers */
#define JIT_FREE_BATCH 8
#define JIT_FREE_AT 48
#define JIT_FREE_FRAME (JIT_FREE_AT + JIT_FREE_BATCH * 16 + JIT_SUB_ODD)
#define JIT_FREE_ELEMENTS 64
#ifdef RV_CBV_CHECK
#define JIT_FREE_CLOSURES FALSE
#else
#define JIT_FREE_CLOSURES TRUE
#endif

/* calls fn(rt, p, tag) with p in JR_X and the tag in JR_Y. Changes no other register. */
static uint32_t jit_free_c(Jit *j, const void *fn)
{
    uint32_t start = j->p - j->buf, g = JR_GPRS & ~JR_SAVED;
    int n = (__builtin_popcount(g) + __builtin_popcount(JR_XMMS) + 1) & ~1, r, k, at;
    e_sub_in(j);
    e_alui(j, 1, X_SUB, JR_SP, n * 8 + JIT_SUB_ODD);
    for (k = 0; k < 2; k++) {
        for (r = at = 0; r < 16; r++) {
            if (g >> r & 1) {
                if (k)
                    e_load(j, 1, r, JR_SP, 8 * at++);
                else
                    e_store(j, 1, r, JR_SP, 8 * at++);
            }
            if (JR_XMMS >> r & 1) {
                if (k)
                    e_movsd_load(j, r, JR_SP, -1, 8 * at++);
                else
                    e_movsd_store(j, r, JR_SP, -1, 8 * at++);
            }
        }
        if (!k) {
            e_mov(j, 1, JR_A2, JR_Y);
            e_mov(j, 1, JR_A1, JR_X);
            e_mov(j, 1, JR_A0, JR_RT);
            e_call(j, fn);
        }
    }
    e_alui(j, 1, X_ADD, JR_SP, n * 8 + JIT_SUB_ODD);
    e_sub_out(j);
    return start;
}

/* the small block p goes to the front cache, or to js_free_rt. Changes JR_X and JR_Y. */
static void jit_free_give(Jit *j, int p, uint32_t to_c)
{
    uint32_t full, done;
    if (!JS_MALLOC_LARGE_BLOCKS_ONLY) {
        e_load(j, 0, JR_X, p, -(int)sizeof(JSMallocBlockHeader));
        e_shift(j, X_SHR, JR_X, 12);
        e_alui(j, 0, X_AND, JR_X, 0xff0);
        e_alu(j, 1, X_ADD, JR_X, JR_RT);
#define FRONT(field) ((int32_t)(offsetof(JSRuntime, malloc_ctx.front) + offsetof(JFront, field)))
        e_load(j, 0, JR_Y, JR_X, FRONT(count));
        e_cmpm(j, 0, JR_Y, JR_X, FRONT(most));
        full = e_jcc(j, CC_GE);
        e_alui(j, 0, X_ADD, JR_Y, 1);
        e_store(j, 0, JR_Y, JR_X, FRONT(count));
        e_load(j, 1, JR_Y, JR_X, FRONT(head));
        e_store(j, 1, JR_Y, p, 0);
        e_lea(j, 1, JR_Y, p, -(int)sizeof(JSMallocBlockHeader));
        e_store(j, 1, JR_Y, JR_X, FRONT(head));
#undef FRONT
        done = e_jmp(j);
        e_patch(j, full, j->p - j->buf);
    }
    e_mov(j, 1, JR_X, p);
    e_sub(j, to_c);
    if (!JS_MALLOC_LARGE_BLOCKS_ONLY)
        e_patch(j, done, j->p - j->buf);
}
_Static_assert(offsetof(JSMallocBlockHeader, block_size_idx) == 2 && JS_MALLOC_BLOCK_SIZE_COUNT <= 32, "jit_free_give");

_Static_assert(offsetof(JSRuntime, malloc_gc_threshold) == offsetof(JSRuntime, tmp_obj_list) +
               sizeof(struct list_head) + 8, "the phase of the collector");

/* the object at p leaves its list. Changes JR_X and JR_Y. */
static void jit_free_unlink(Jit *j, int p)
{
    e_load(j, 1, JR_X, p, offsetof(struct list_head, prev));
    e_load(j, 1, JR_Y, p, offsetof(struct list_head, next));
    e_store(j, 1, JR_Y, JR_X, offsetof(struct list_head, next));
    e_store(j, 1, JR_X, JR_Y, offsetof(struct list_head, prev));
}
/* the value at base + disp is given back. It waits when nothing else has it. Goes to again. Changes JR_X, JR_Y.
   wait: 16 for each value that waits, and how many are left of those taken at once. */
static void jit_free_held(Jit *j, int base, int disp, int wait, uint32_t again)
{
    e_load(j, 1, JR_Y, base, disp + offsetof(JSValue, tag));
    e_alu(j, 0, X_TEST, JR_Y, JR_Y);
    e_patch(j, e_jcc(j, CC_NS), again);
    e_load(j, 1, JR_X, base, disp);
    e_decm(j, JR_X, -4);
    e_patch(j, e_jcc(j, CC_G), again);
    e_alui(j, 1, X_SUB, JR_SP, 16);
    e_store(j, 1, JR_X, JR_SP, 0);
    e_store(j, 1, JR_Y, JR_SP, 8);
    e_alui(j, 0, X_ADD, wait, 16);
    e_jmp_to(j, again);
}

static void jit_free_thunk(Jit *j)
{
    enum { P = JR_A0, AT = JR_A1, FIRST = JR_A2, WAIT = JR_A4 };
    const int REF = __builtin_ctz(JR_SAVED);
    const int saved[] = { P, AT, FIRST, WAIT, REF };
    struct { JSObject o; JSShape sh; JSString s; } z;
    uint32_t object, next, loop, held, c_value, c_block, c_ref = 0, is_array, is_func, closure = 0, near, out, slow[40], other[4];
    uint32_t plain, plain_object, plain_array, text, func[2], bits[2], not, give, cell, open, taken, many, more, what;
    int i, k, n = 0, m = 0, plain_at = 0, lazy_at = 0;
    /* the bits of the fields */
    memset(&z, 0, sizeof(z));
    z.sh.jit_plain = 1;
    while (!((uint8_t *)&z.sh)[plain_at])
        plain_at++;
    plain = ((uint8_t *)&z.sh)[plain_at];
    bits[0] = plain;
    memset(&z.sh, 0, sizeof(z.sh));
    z.sh.jit_lazy = 1;
    while (!((uint8_t *)&z.sh)[lazy_at])
        lazy_at++;
    bits[1] = ((uint8_t *)&z.sh)[lazy_at];
    z.o.extensible = 1;
    z.o.class_id = JS_CLASS_BYTECODE_FUNCTION;
    func[0] = get_u32((uint8_t *)&z.o + sizeof(JSGCObjectHeader));
    z.o.is_constructor = 1;
    func[1] = get_u32((uint8_t *)&z.o + sizeof(JSGCObjectHeader));
    z.o.is_constructor = 0;
    z.o.class_id = JS_CLASS_OBJECT;
    plain_object = get_u32((uint8_t *)&z.o + sizeof(JSGCObjectHeader));
    z.o.fast_array = z.o.is_exotic = 1;
    z.o.class_id = JS_CLASS_ARRAY;
    plain_array = get_u32((uint8_t *)&z.o + sizeof(JSGCObjectHeader));
    z.s.plain = 1;
    text = ~get_u32((uint8_t *)&z.s + 4);

    c_value = jit_free_c(j, __JS_FreeValueRT);
    c_block = jit_free_c(j, js_free_rt);
    if (JIT_FREE_CLOSURES)
        c_ref = jit_free_c(j, free_var_ref);

    j->t_free = j->p - j->buf;
    e_sub_in(j);
    e_alui(j, 1, X_SUB, JR_SP, JIT_FREE_FRAME);
    for (i = 0; i < 5; i++)
        e_store(j, 1, saved[i], JR_SP, i * 8);
    e_movi(j, WAIT, 0);

    e_alui(j, 0, X_CMP, JR_Y, JS_TAG_OBJECT);
    other[m++] = e_jcc(j, CC_NE);
    object = j->p - j->buf;
    /* not while something else frees */
    e_alumi(j, 0, X_CMP, JR_RT, -1, offsetof(JSRuntime, tmp_obj_list) + sizeof(struct list_head), JS_GC_PHASE_NONE);
    slow[n++] = e_jcc(j, CC_NE);
    e_mov(j, 1, P, JR_X);
    e_load(j, 1, JR_Y, P, offsetof(JSObject, shape));
    e_alumi(j, 0, X_CMP, P, -1, offsetof(JSObject, weakref_count), 0);
    slow[n++] = e_jcc(j, CC_NE);
    e_alui(j, 0, X_CMP, WAIT, JIT_FREE_WAIT * 16);
    slow[n++] = e_jcc(j, CC_G);
    e_load(j, 0, AT, JR_Y, offsetof(JSShape, prop_count));
    e_alumi(j, 0, X_CMP, P, -1, sizeof(JSGCObjectHeader), plain_object);
    is_array = e_jcc(j, CC_NE);
    /* every key is for a value, and the JIT has a reference of the shape */
    e_testm(j, JR_Y, plain_at, plain);
    slow[n++] = e_jcc(j, CC_E);
    e_alui(j, 0, X_CMP, AT, JS_FREE_PLAIN_KEYS);
    slow[n++] = e_jcc(j, CC_G);
    /* the properties are in the object, or in a small block */
    e_lea(j, 1, JR_X, P, offsetof(JSObject, u));
    e_load(j, 1, FIRST, P, offsetof(JSObject, prop));
    e_alu(j, 1, X_CMP, FIRST, JR_X);
    k = e_jcc(j, CC_E);
    e_mov(j, 1, JR_X, P);
    if (JS_MALLOC_LARGE_BLOCKS_ONLY) {
        /* the allocator of this build does not say */
    } else {
        e_cmp16(j, FIRST, -(int)sizeof(JSMallocBlockHeader), FREE_NIL);
        slow[n++] = e_jcc(j, CC_E);
    }
    e_patch(j, k, j->p - j->buf);

    loop = j->p - j->buf;
    e_decm(j, JR_Y, -4);
    jit_free_unlink(j, P);
    /* the values from AT down to FIRST, so that the last one waits longest */
    e_shl4(j, AT);
    e_alu(j, 1, X_ADD, AT, FIRST);
    held = j->p - j->buf;
    e_alu(j, 1, X_CMP, AT, FIRST);
    next = e_jcc(j, CC_E);
    e_alui(j, 1, X_SUB, AT, sizeof(JSValue));
    jit_free_held(j, AT, 0, WAIT, held);
    e_patch(j, next, j->p - j->buf);
    e_lea(j, 1, JR_X, P, offsetof(JSObject, u));
    e_alu(j, 1, X_CMP, JR_X, FIRST);
    i = e_jcc(j, CC_E);
    if (JIT_FREE_CLOSURES) {
        e_cmp16(j, P, offsetof(JSObject, class_id), JS_CLASS_BYTECODE_FUNCTION);
        closure = e_jcc(j, CC_E);
    }
    /* the elements of a small array are in its block too: js_values_inline */
    e_alui(j, 1, X_ADD, JR_X, sizeof(JSObject) + sizeof(JSProperty) - offsetof(JSObject, u));
    e_alu(j, 1, X_CMP, JR_X, FIRST);
    k = e_jcc(j, CC_NE);
    e_cmp16(j, P, offsetof(JSObject, class_id), JS_CLASS_ARRAY);
    near = e_jcc(j, CC_E);
    e_patch(j, k, j->p - j->buf);
    /* FIRST is a block of its own: the elements of an array, which can have none, or properties */
    e_alu(j, 1, X_TEST, FIRST, FIRST);
    k = e_jcc(j, CC_E);
    jit_free_give(j, FIRST, c_block);
    e_patch(j, k, j->p - j->buf);
    e_patch(j, i, j->p - j->buf);
    e_patch(j, near, j->p - j->buf);
    next = j->p - j->buf;
    jit_free_give(j, P, c_block);

    held = j->p - j->buf;
    e_alu(j, 0, X_TEST, WAIT, WAIT);
    out = e_jcc(j, CC_E);
    e_mov(j, 0, JR_Y, WAIT);
    e_alui(j, 0, X_AND, JR_Y, 15);
    taken = e_jcc(j, CC_NE);
    e_alui(j, 0, X_CMP, WAIT, JIT_FREE_BATCH / 2 * 16);
    many = e_jcc(j, CC_GE);
    e_alui(j, 0, X_SUB, WAIT, 16);
    e_load(j, 1, JR_X, JR_SP, 0);
    e_load(j, 1, JR_Y, JR_SP, 8);
    e_alui(j, 1, X_ADD, JR_SP, 16);
    what = j->p - j->buf;
    e_alui(j, 0, X_CMP, JR_Y, JS_TAG_OBJECT);
    e_patch(j, e_jcc(j, CC_E), object);
    e_patch(j, other[0], j->p - j->buf);
    e_alui(j, 0, X_CMP, JR_Y, JS_TAG_STRING);
    other[m++] = e_jcc(j, CC_NE);
    /* js_string_atom_or_key */
    e_testm(j, JR_X, 4, text);
    other[m++] = e_jcc(j, CC_NE);
    if (!JS_MALLOC_LARGE_BLOCKS_ONLY) {
        e_cmp16(j, JR_X, -(int)sizeof(JSMallocBlockHeader), FREE_NIL);
        other[m++] = e_jcc(j, CC_E);
    }
    e_mov(j, 1, P, JR_X);
    e_jmp_to(j, next);

    /* takes some of those that wait, the last one first */
    e_patch(j, many, j->p - j->buf);
    e_lea(j, 1, FIRST, JR_SP, JIT_FREE_AT);
    e_alu(j, 1, X_ADD, FIRST, WAIT);
    e_movi(j, AT, JIT_FREE_BATCH / 2);
    e_alui(j, 0, X_CMP, WAIT, JIT_FREE_BATCH * 16);
    k = e_jcc(j, CC_L);
    e_movi(j, AT, JIT_FREE_BATCH);
    e_patch(j, k, j->p - j->buf);
    e_alu(j, 0, X_ADD, WAIT, AT);
    more = j->p - j->buf;
    e_load(j, 1, JR_X, JR_SP, 0);
    e_load(j, 1, JR_Y, JR_SP, 8);
    e_alui(j, 1, X_ADD, JR_SP, 16);
    e_alui(j, 0, X_SUB, WAIT, 16);
    e_alui(j, 0, X_SUB, AT, 1);
    e_index(j, P, AT, 4);
    e_alu(j, 1, X_ADD, P, FIRST);
    e_store(j, 1, JR_X, P, 0);
    e_store(j, 1, JR_Y, P, 8);
    e_alui(j, 0, X_CMP, JR_Y, JS_TAG_OBJECT);
    k = e_jcc(j, CC_NE);
    /* what an array has, or the first two values of an object. Any number will do for a prefetch. */
    e_alumi(j, 0, X_CMP, JR_X, -1, sizeof(JSGCObjectHeader), plain_array);
    i = e_jcc(j, CC_NE);
    e_load(j, 1, JR_X, JR_X, offsetof(JSObject, u.array.u.values));
    e_prefetch(j, JR_X, 0);
    e_prefetch(j, JR_X, 64);
    e_prefetch(j, JR_X, 128);
    not = e_jmp(j);
    e_patch(j, i, j->p - j->buf);
    e_load(j, 1, JR_Y, JR_X, offsetof(JSObject, u));
    e_prefetch(j, JR_Y, 0);
    e_load(j, 1, JR_Y, JR_X, offsetof(JSObject, u) + sizeof(JSProperty));
    e_prefetch(j, JR_Y, 0);
    e_patch(j, not, j->p - j->buf);
    e_patch(j, k, j->p - j->buf);
    e_alu(j, 0, X_TEST, AT, AT);
    e_patch(j, e_jcc(j, CC_NE), more);
    e_mov(j, 0, JR_Y, WAIT);
    e_alui(j, 0, X_AND, JR_Y, 15);
    /* the next one of them: JR_Y is how many there are */
    e_patch(j, taken, j->p - j->buf);
    e_lea(j, 1, JR_X, JR_SP, JIT_FREE_AT - 16);
    e_alui(j, 0, X_SUB, WAIT, 1);
    e_index(j, JR_Y, JR_Y, 4);
    e_alu(j, 1, X_ADD, JR_X, JR_Y);
    e_mov(j, 0, JR_Y, WAIT);
    e_alui(j, 0, X_AND, JR_Y, -16);
    e_alu(j, 1, X_ADD, JR_X, JR_Y);
    e_load(j, 1, JR_Y, JR_X, 8);
    e_load(j, 1, JR_X, JR_X, 0);
    e_jmp_to(j, what);

    e_patch(j, is_array, j->p - j->buf);
    e_alumi(j, 0, X_CMP, P, -1, sizeof(JSGCObjectHeader), plain_array);
    is_func = e_jcc(j, CC_NE);
    /* only the length, and not the last reference of the shape */
    e_alui(j, 0, X_CMP, AT, 1);
    slow[n++] = e_jcc(j, CC_NE);
    e_alumi(j, 0, X_CMP, JR_Y, -1, -4, 1);
    slow[n++] = e_jcc(j, CC_LE);
    e_lea(j, 1, FIRST, P, sizeof(JSObject));
    e_cmpm(j, 1, FIRST, P, offsetof(JSObject, prop));
    slow[n++] = e_jcc(j, CC_NE);
    e_load(j, 0, AT, P, offsetof(JSObject, u.array.count));
    e_alui(j, 0, X_CMP, AT, JIT_FREE_ELEMENTS);
    slow[n++] = e_jcc(j, CC_A);
    /* js_array_block */
    e_alumi(j, 0, X_CMP, P, -1, offsetof(JSObject, u.array.u1.skip), 0);
    slow[n++] = e_jcc(j, CC_NE);
    e_load(j, 1, FIRST, P, offsetof(JSObject, u.array.u.values));
    e_alu(j, 1, X_TEST, FIRST, FIRST);
    e_patch(j, e_jcc(j, CC_E), loop);
    e_lea(j, 1, JR_X, P, sizeof(JSObject) + sizeof(JSProperty));
    e_alu(j, 1, X_CMP, JR_X, FIRST);
    e_patch(j, e_jcc(j, CC_E), loop);
    e_mov(j, 1, JR_X, P);
    if (JS_MALLOC_LARGE_BLOCKS_ONLY) {
        e_jmp_to(j, loop);
    } else {
        e_cmp16(j, FIRST, -(int)sizeof(JSMallocBlockHeader), FREE_NIL);
        e_patch(j, e_jcc(j, CC_NE), loop);
    }

    if (!JIT_FREE_CLOSURES) {
        slow[n++] = is_func;
    } else {
        /* a closure, whose variables are in its block. k: with a prototype that is not made yet */
        not = is_func;
        for (k = 0; k < 2; k++) {
            e_patch(j, not, j->p - j->buf);
            e_alumi(j, 0, X_CMP, P, -1, sizeof(JSGCObjectHeader), func[k]);
            not = e_jcc(j, CC_NE);
            e_testm(j, JR_Y, k ? lazy_at : plain_at, bits[k]);
            slow[n++] = e_jcc(j, CC_E);
            if (!k) {
                e_alui(j, 0, X_CMP, AT, JS_FREE_PLAIN_KEYS);
                slow[n++] = e_jcc(j, CC_G);
            }
            e_lea(j, 1, FIRST, P, sizeof(JSFuncObject));
            e_cmpm(j, 1, FIRST, P, offsetof(JSObject, prop));
            slow[n++] = e_jcc(j, CC_NE);
            if (!JS_MALLOC_LARGE_BLOCKS_ONLY) {
                /* with many variables it is no small block */
                e_cmp16(j, P, -(int)sizeof(JSMallocBlockHeader), FREE_NIL);
                slow[n++] = e_jcc(j, CC_E);
            }
            e_alumi(j, 1, X_CMP, P, -1, offsetof(JSObject, u.func.home_object), 0);
            slow[n++] = e_jcc(j, CC_NE);
            e_load(j, 1, REF, P, offsetof(JSObject, u.func.function_bytecode));
            e_alu(j, 1, X_TEST, REF, REF);
            slow[n++] = e_jcc(j, CC_E);
            e_alumi(j, 0, X_CMP, REF, -1, -4, 1);
            slow[n++] = e_jcc(j, CC_LE);
            e_alumi(j, 0, X_CMP, REF, -1, offsetof(JSFunctionBytecode, closure_var_count), JIT_FREE_ELEMENTS);
            slow[n++] = e_jcc(j, CC_G);
            if (k) {
                /* the bytecode has a reference of the realm too */
                e_load(j, 1, REF, FIRST, 2 * sizeof(JSProperty) + offsetof(JSProperty, u.init.realm_and_id));
                e_alui(j, 1, X_AND, REF, -4);
                e_decm(j, REF, -4);
                e_movi(j, AT, 2);
            }
            e_jmp_to(j, loop);
        }
        slow[n++] = not;

        /* after its properties */
        give = next;
        e_patch(j, closure, j->p - j->buf);
        e_load(j, 1, REF, P, offsetof(JSObject, u.func.function_bytecode));
        e_decm(j, REF, -4);
        e_load(j, 0, AT, REF, offsetof(JSFunctionBytecode, closure_var_count));
        e_load(j, 1, FIRST, P, offsetof(JSObject, u.func.var_refs));
        e_alu(j, 1, X_TEST, FIRST, FIRST);
        e_patch(j, e_jcc(j, CC_E), give);
        loop = j->p - j->buf;
        e_alui(j, 0, X_SUB, AT, 1);
        e_patch(j, e_jcc(j, CC_S), give);
        e_index(j, JR_Y, AT, 3);
        e_loadx(j, 1, REF, FIRST, JR_Y, 0);
        e_alu(j, 1, X_TEST, REF, REF);
        e_patch(j, e_jcc(j, CC_E), loop);
        /* what pvalue points at says what it is */
        e_load(j, 1, JR_X, REF, offsetof(JSVarRef, pvalue));
        e_alu(j, 1, X_SUB, JR_X, REF);
        e_alui(j, 1, X_CMP, JR_X, JS_CELL_REF_OFS);
        cell = e_jcc(j, CC_E);
        e_alumi(j, 0, X_CMP, REF, -1, -4, 1);
        not = e_jcc(j, CC_E);
        e_decm(j, REF, -4);
        e_jmp_to(j, loop);
        e_patch(j, not, j->p - j->buf);
        e_alui(j, 1, X_CMP, JR_X, offsetof(JSVarRef, value));
        open = e_jcc(j, CC_NE);
        jit_free_unlink(j, REF);
        /* its value, which waits, and its block */
        e_load(j, 1, JR_Y, REF, offsetof(JSVarRef, value) + offsetof(JSValue, tag));
        e_alu(j, 0, X_TEST, JR_Y, JR_Y);
        not = e_jcc(j, CC_NS);
        e_load(j, 1, JR_X, REF, offsetof(JSVarRef, value));
        e_decm(j, JR_X, -4);
        i = e_jcc(j, CC_G);
        e_alui(j, 1, X_SUB, JR_SP, 16);
        e_store(j, 1, JR_X, JR_SP, 0);
        e_store(j, 1, JR_Y, JR_SP, 8);
        e_alui(j, 0, X_ADD, WAIT, 16);
        e_patch(j, i, j->p - j->buf);
        e_patch(j, not, j->p - j->buf);
        jit_free_give(j, REF, c_block);
        e_jmp_to(j, loop);
        /* the variable of a frame that has not ended */
        e_patch(j, open, j->p - j->buf);
        e_mov(j, 1, JR_X, REF);
        e_sub(j, c_ref);
        e_jmp_to(j, loop);
        e_patch(j, cell, j->p - j->buf);
        jit_free_held(j, REF, JS_CELL_REF_OFS + offsetof(JSValueCell, value), WAIT, loop);
    }

    /* JR_X is the object */
    for (i = 0; i < n; i++)
        e_patch(j, slow[i], j->p - j->buf);
    e_movi(j, JR_Y, (int64_t)JS_TAG_OBJECT);
    for (i = 1; i < m; i++)
        e_patch(j, other[i], j->p - j->buf);
    e_sub(j, c_value);
    e_jmp_to(j, held);

    e_patch(j, out, j->p - j->buf);
    for (i = 0; i < 5; i++)
        e_load(j, 1, saved[i], JR_SP, i * 8);
    e_alui(j, 1, X_ADD, JR_SP, JIT_FREE_FRAME);
    e_sub_out(j);
}

/* ---- blocks for new objects, arrays and strings ---- */

#define FRONT(idx, field) ((int32_t)(offsetof(JSRuntime, malloc_ctx.front) + (idx) * sizeof(JFront) + \
                                     offsetof(JFront, field)))
/* the list of the front cache for blocks of size bytes, or -1 */
static int jit_front(size_t size)
{
    if (JS_MALLOC_LARGE_BLOCKS_ONLY || size > JS_OBJ_INLINE_MAX_SIZE)
        return -1;
    return js_front_index[(size + (JS_MALLOC_ALIGN - 1)) / JS_MALLOC_ALIGN];
}

/* the first block of the list idx, whose header is at b, leaves it. Changes JR_X. */
static void jit_front_take(Jit *j, int idx, int b)
{
    e_load(j, 1, JR_X, b, sizeof(JSMallocBlockHeader));
    e_store(j, 1, JR_X, JR_RT, FRONT(idx, head));
    e_decm(j, JR_RT, FRONT(idx, count));
    e_alui(j, 1, X_ADD, b, sizeof(JSMallocBlockHeader));
}

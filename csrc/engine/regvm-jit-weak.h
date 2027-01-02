/* Machine code keeps the objects and the shapes that it compares with (Jit.pins), and through them all that they
   reach: the data of a part of the program that has ended, as long as the code is there. So from time to time a full
   collection runs in which these references do not count (jit_collect). It runs when no machine code does: then no
   frame has a constant of the code without a reference of its own.

   Code for an object that is garbage never goes on after its check, as long as no other object comes to that
   address. So such an object is freed as one with a weak reference is: its block stays. A shape is no garbage while its
   prototype is not, as the code can make objects with it. The block of one that is stays too. The bytecode of a
   function stays as it is: when there is much of it that the program has no more, all code goes. */
#define JIT_GONE (4u << 20)
static void jit_gc_decref(JSRuntime *rt)
{
    Jit *j = rt->jit;
    JFunc *f;
    int i;
    for (f = j->funcs; f; f = f->next)
        gc_decref_child(rt, &f->rf->b->header);
    for (i = 0; i < j->npin; i++) {
        int tag = JS_VALUE_GET_TAG(j->pins[i]);
        if (tag == JS_TAG_OBJECT || tag == JS_TAG_UNINITIALIZED)
            gc_decref_child(rt, JS_VALUE_GET_PTR(j->pins[i]));
    }
}
/* All that the program reaches is known, and what was added to it here. First the bytecode is, then the shapes that stay. */
static void jit_gc_more(JSRuntime *rt)
{
    Jit *j = rt->jit;
    JFunc *f;
    BOOL realm = FALSE;
    int i;
    if (rt->gc_jit == 1) {
        rt->gc_jit = 2;
        j->gone = 0;
        for (f = j->funcs; f; f = f->next) {
            JSFunctionBytecode *b = f->rf->b;
            if (!js_rc(b)->ref_count) {
                j->gone += sizeof(*b) + b->byte_code_len + b->debug.source_len;
                /* of a context that has ended: it has all built-in objects */
                if (b->realm && !js_rc(b->realm)->ref_count)
                    realm = TRUE;
            }
        }
        for (f = j->funcs; f; f = f->next)
            gc_scan_incref_child(rt, &f->rf->b->header);
        if (realm)
            j->gone = (size_t)-1;
        if (j->gone)
            return;
    }
    if (rt->gc_jit == 3)
        return;
    rt->gc_jit = 3;
    for (i = 0; i < j->npin; i++) {
        JSShape *sh = JS_VALUE_GET_PTR(j->pins[i]);
        if (JS_VALUE_GET_TAG(j->pins[i]) != JS_TAG_UNINITIALIZED)
            continue;
        if (js_rc(sh)->ref_count > 0 || !sh->proto || js_rc(sh->proto)->ref_count > 0)
            gc_scan_incref_child(rt, &sh->header);
    }
}
static void jit_gc_objects(JSRuntime *rt)
{
    Jit *j = rt->jit;
    int i;
    for (i = 0; i < j->npin; i++) {
        void *p = JS_VALUE_GET_PTR(j->pins[i]);
        int tag = JS_VALUE_GET_TAG(j->pins[i]);
        if (tag == JS_TAG_OBJECT && js_rc(p)->mark) {
            /* garbage: gc_keep has not been there */
            ((JSObject *)p)->weakref_count++;
            j->pins[i] = JS_MKPTR(JIT_PIN_HUSK, p);
        } else if (tag == JS_TAG_OBJECT) {
            js_rc(p)->ref_count++;
        } else if (tag == JS_TAG_UNINITIALIZED && js_rc(p)->mark) {
            /* the reference is the one that jit_gc_free gives back */
            js_rc(p)->ref_count++;
            ((JSShape *)p)->jit_husk = TRUE;
            j->pins[i] = JS_MKPTR(JIT_PIN_SHAPE_HUSK, p);
        }
    }
}
/* the garbage is being freed */
static void jit_gc_free(JSRuntime *rt)
{
    Jit *j = rt->jit;
    int i;
    for (i = 0; i < j->npin; i++) {
        JSShape *sh = JS_VALUE_GET_PTR(j->pins[i]);
        if (JS_VALUE_GET_TAG(j->pins[i]) == JIT_PIN_SHAPE_HUSK && sh->jit_husk == TRUE && js_rc(sh)->ref_count > 0)
            js_free_shape(rt, sh);
    }
}

#ifdef JIT_STATS
extern char *real_env(const char *); extern int real_puts(const char *, size_t);
#endif
/* A full collection is due. It waits until no machine code runs, but not for ever: when the heap grows by another
   quarter, or is close to its limit, js_collect runs one in which all that the code has stays. */
static BOOL jit_collects(JSRuntime *rt)
{
    Jit *j = rt->jit;
    size_t limit = rt->malloc_ctx.heap.limit_set;
    if (!j || !j->npin || j->grown || rt->gc_phase != JS_GC_PHASE_NONE)
        return FALSE;
    if (limit && rt->malloc_ctx.heap.count > limit / 2)
        return FALSE;
    j->grown = TRUE;
    rt->gc_full_at += rt->gc_full_at / 4;
    if (rt->jit_ticks > 0 && rt->jit_ticks <= JIT_FIRST)
        rt->jit_ticks = 0;
    return TRUE;
}

/* No machine code runs. */
static void jit_collect(Jit *j)
{
    JSRuntime *rt = j->rt;
    j->grown = FALSE;
    j->collected++;
    if (!(j->collected & (j->collected - 1))) {
        /* Now and then all code goes: what is made when the program is warm lies closer together, and has no
           versions for what is gone. */
        jit_reset(j);
        JS_RunGC(rt);
        return;
    }
    if (rt->gc_phase == JS_GC_PHASE_NONE) {
#ifdef JIT_STATS
        size_t before = rt->malloc_ctx.heap.count;
        int i, n[2] = { 0, 0 };
#endif
        j->gone = 0;
        rt->gc_jit = 1;
        JS_RunGC(rt);
        rt->gc_jit = 0;
#ifdef JIT_STATS
        for (i = 0; i < j->npin; i++) {
            n[0] += JS_VALUE_GET_TAG(j->pins[i]) == JIT_PIN_HUSK;
            n[1] += JS_VALUE_GET_TAG(j->pins[i]) == JIT_PIN_SHAPE_HUSK;
        }
        if (real_env("JWEAK")) {
            char b[200];
            real_puts(b, snprintf(b, sizeof(b), "WEAK %d -> %d KB, pins %d, dead objects %d, dead shapes %d, bytecode %d KB\n",
                                  (int)(before >> 10), (int)(rt->malloc_ctx.heap.count >> 10), j->npin, n[0], n[1], (int)(j->gone >> 10)));
        }
#endif
    }
    if (j->gone >= JIT_GONE && j->gone > rt->malloc_ctx.heap.count / 8) {
        jit_reset(j);
        j->gone = 0;
        JS_RunGC(rt);
    }
}

/* JIT_WEAK is for tests: one of so many calls collects. */
#ifdef JIT_WEAK
static BOOL jit_weak_now(void) { static uint32_t n; return ++n % JIT_WEAK == 0; }
#else
#define jit_weak_now() FALSE
#endif

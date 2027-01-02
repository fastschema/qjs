/*
 * Copyright (c) 2026 The liustack/beastjs Authors.
 * SPDX-License-Identifier: MIT
 * Use of this source code is governed by the MIT license in LICENSE at the
 * root of this repository.
 */

/* The first ops of the register loop: moves, constants, add and sub, lt and
   strict_eq with their branches, jumps, fields, closure variables read,
   calls and the free and poll of a slot. Read once for each part, see
   regvm-areas.h. */

#if RV_PART == RV_PART_LIST
/* d: destination slot, a b s o v t f: operand slots, k: index into the
   constants, off: int16 from the end of the instruction, atom: u32. An L in
   the name: d is a local, its old value is freed. A K: the second operand
   is a constant. A T: the object operand is a temp, freed after. */
RV_OP(MOV)      /* d s       temp d = s, with a reference */
RV_OP(MOVL)     /* d s       local d = s, with a reference */
RV_OP(SETL)     /* d t       local d = t, moved */
RV_OP(LOADK)    /* d k */
RV_OP(LOADKL)   /* d k */
RV_OP(LOADKR)   /* d k       a constant with a reference count, which it takes */
RV_OP(LOADKRL)  /* d k */
RV_OP(ADD) RV_OP(ADDL) RV_OP(ADDK) RV_OP(ADDKL)       /* d a b|k */
RV_OP(SUB) RV_OP(SUBL) RV_OP(SUBK) RV_OP(SUBKL)       /* d a b|k */
RV_OP(KADD) RV_OP(KSUB)                               /* d k b: the constant on the left */
RV_OP(JF) RV_OP(JT)                                   /* s off */
RV_OP(GOTO)                                           /* off */
RV_OP(GETF) RV_OP(GETFT)                              /* d o atom slot id */
RV_OP(GETFL)                                          /* d o atom slot id: GETF into the local d */
/* slot, id: u32 each, the cache of the site: the slot of the data property
   it last found, RV_GETF_NONE before, and 0, or for a key of the prototype
   the id of the shape of the object (RV_GETFIELD) */
#define RV_GETF_NONE 0xffffffffu
RV_OP(PUTF)                                           /* o v flags atom slot id0 id1 epoch step */
/* slot, id0, id1, epoch: u32 each, step: u64, the cache of the site: the
   slot of the own key it last set, RV_GETF_NONE before, and the step it last
   made, the shape step of the id id1 an object of the id id0 took, in the
   epoch of the runtime, RV_STEP_NONE before (RV_PUTF) */
#define RV_STEP_NONE 0xffffffffu
#define RV_PUTF_LEN 31 /* the operands, after the opcode */
RV_OP(GETVR)                                          /* d idx16 */
RV_OP(GETVRL)                                         /* d idx16: GETVR into the local d */
RV_OP(CALL)     /* w argc: func and arguments at w, this undefined */
RV_OP(CALLM)    /* w argc: the same, this the temp at w - 1 */
RV_OP(CALLML)   /* t w argc: the same, this the local t */
RV_OP(CALLD) RV_OP(CALLMD) RV_OP(CALLMLD) /* as CALL, CALLM and CALLML, the result dropped */
RV_OP(CALLS)    /* w argc k s..: CALL whose last k arguments it copies into the window from s */
RV_OP(CALLSD)   /* w argc k s..: the same, the result dropped */
RV_OP(RET) RV_OP(RETL) RV_OP(RETK) RV_OP(RETU)        /* t | s | k | -, any fofs, run in regvm-run.h */
RV_OP(FREE)                                           /* t */
RV_OP(POLL)
RV_OP(MOVT)                                           /* d s: temp d = temp s, moved, s left as it was */
RV_OP(SWAP)                                           /* a b: the values of temps a and b exchanged */
RV_OP(JIT)                                            /* qjs: machine code goes on here, see regvm-jit.h */
#elif RV_PART == RV_PART_INFO
    case OP_get_loc: case OP_put_loc: case OP_set_loc:
    case OP_get_arg: case OP_put_arg: case OP_set_arg:
    case OP_get_loc0: case OP_get_loc1: case OP_get_loc2: case OP_get_loc3:
    case OP_put_loc0: case OP_put_loc1: case OP_put_loc2: case OP_put_loc3:
    case OP_set_loc0: case OP_set_loc1: case OP_set_loc2: case OP_set_loc3:
    case OP_get_arg0: case OP_get_arg1: case OP_get_arg2: case OP_get_arg3:
    case OP_put_arg0: case OP_put_arg1: case OP_put_arg2: case OP_put_arg3:
    case OP_set_arg0: case OP_set_arg1: case OP_set_arg2: case OP_set_arg3:
    case OP_get_loc8: case OP_put_loc8: case OP_set_loc8:
    case OP_push_i32: case OP_push_i8: case OP_push_i16:
    case OP_push_minus1: case OP_push_0: case OP_push_1: case OP_push_2:
    case OP_push_3: case OP_push_4: case OP_push_5: case OP_push_6: case OP_push_7:
    case OP_undefined: case OP_null: case OP_push_true: case OP_push_false:
    case OP_add: case OP_sub:
    case OP_dup: case OP_nip: case OP_swap: case OP_insert2: case OP_insert3:
    case OP_perm3: case OP_rot3r:
    case OP_push_atom_value: case OP_push_const8: case OP_push_const:
    case OP_push_empty_string: case OP_push_bigint_i32:
    case OP_inc_loc: case OP_dec_loc:
    case OP_get_field: case OP_get_field2: case OP_get_length: case OP_put_field:
    case OP_get_loc0_get_field: case OP_get_loc8_get_field:
    case OP_get_arg0_get_field: case OP_get_arg1_get_field:
    case OP_get_var_ref0: case OP_get_var_ref1: case OP_get_var_ref2:
    case OP_get_var_ref3: case OP_get_var_ref:
    case OP_push_this: case OP_drop: case OP_nop:
        return 0;
    case OP_if_false: case OP_if_true:
        *target = rv_old_target(pos, 1 + (int64_t)(int32_t)get_u32(bc + pos + 1));
        return 0;
    case OP_if_false8: case OP_if_true8:
        *target = rv_old_target(pos, 1 + (int8_t)bc[pos + 1]);
        return 0;
    case OP_goto:
        *target = rv_old_target(pos, 1 + (int64_t)(int32_t)get_u32(bc + pos + 1));
        *term = 1;
        return 0;
    case OP_goto8:
        *target = rv_old_target(pos, 1 + (int8_t)bc[pos + 1]);
        *term = 1;
        return 0;
    case OP_goto16:
        *target = rv_old_target(pos, 1 + (int16_t)get_u16(bc + pos + 1));
        *term = 1;
        return 0;
    case OP_call0: case OP_call1: case OP_call2: case OP_call3: case OP_call:
        *npop = 1 + rv_old_argc(bc + pos, op);
        *npush = 1;
        return 0;
    case OP_call_method:
        *npop = 2 + rv_old_argc(bc + pos, op);
        *npush = 1;
        return 0;
    case OP_tail_call:
        *npop = 1 + rv_old_argc(bc + pos, op);
        *npush = 0;
        *term = 1;
        return 0;
    case OP_tail_call_method:
        *npop = 2 + rv_old_argc(bc + pos, op);
        *npush = 0;
        *term = 1;
        return 0;
    case OP_return: case OP_return_undef: case OP_return_async:
        *term = 1;
        return 0;
#elif RV_PART == RV_PART_PASS_FN
/* a read of a name: op (GETF, GETFT or GETFL) into d of the field atom of
   the object in o, with the cache of the site, slot RV_GETF_NONE and id 0
   before its first find: 15 bytes. Every read of a name is emitted here, so
   that none leaves out the words its handler reads and steps over. */
static void rv_emit_getf(RVPass *s, int op, int d, int o, JSAtom atom)
{
    rv_emit(s, op);
    rv_byte(s, d);
    rv_byte(s, o);
    rv_u32(s, atom);
    rv_u32(s, RV_GETF_NONE);
    rv_u32(s, 0);
}

/* dup of a temp then get_field or get_length (a destructuring, o.a.b ??
   ...): the field of the temp into the temp above it, as get_field2 does,
   with no copy of the object. GETF leaves its object where it is. The
   get_field names the instruction, as it does in QuickJS's interpreter. */
static BOOL rv_dup_get_field(RVPass *s, int pos)
{
    int q = pos + 1, d;
    if (s->fold || s->st[s->sp - 1].kind != RV_E_TEMP || q >= s->len || s->leader[q] ||
        (s->bc[q] != OP_get_field && s->bc[q] != OP_get_length))
        return FALSE;
    s->pos = q;
#ifdef RV_INJECT
    s->ipos = q;
#endif
    d = rv_tslot(s, s->sp);
    rv_emit_getf(s, RV_GETF, d, s->st[s->sp - 1].slot,
                 s->bc[q] == OP_get_length ? JS_ATOM_length : get_u32(s->bc + q + 1));
    rv_throws(s, rv_owned(s, 0));
    rv_push(s, RV_E_TEMP, d, 0);
    rv_mark_dst(s, d);
    s->skip_to = q + short_opcode_info(s->bc[q]).size;
    return TRUE;
}

static void rv_one(RVPass *s, int pos);

/* insert2 put_field put_loc l or insert3 put_array_el put_loc l (l = o.f =
   v, l = x[k] = v), and set_loc in place of put_loc: v goes into l first,
   then the put reads it from l, with no copies of v around the put. Only
   where nothing can tell the two orders apart: l a local no closure
   captures, and no catch around, so that an exception of the put leaves the
   function, and l with it. The put names its own instruction, as in QuickJS's
   interpreter. The insert at pos only checks here, and rv_code reads the
   rest after it (RV_DEFER_CHAIN, rv_chain_store), so that rv_one does not
   call itself. */
static BOOL rv_chain_check(RVPass *s, int pos, int put)
{
    int q = pos + 1, r, slot, keep;
    if (s->fold || s->catchpos[pos] >= 0 || q >= s->len || s->bc[q] != put || s->leader[q])
        return FALSE;
    r = q + short_opcode_info(put).size;
    if (r >= s->len || s->leader[r])
        return FALSE;
    switch (s->bc[r]) {
    case OP_put_loc: case OP_put_loc0: case OP_put_loc1: case OP_put_loc2:
    case OP_put_loc3: case OP_put_loc8:
        keep = 0;
        break;
    case OP_set_loc: case OP_set_loc0: case OP_set_loc1: case OP_set_loc2:
    case OP_set_loc3: case OP_set_loc8:
        keep = 1;
        break;
    default:
        return FALSE;
    }
    slot = rv_local_slot(s, s->bc[r], s->bc + r);
    if (rv_far_slot(slot) || rv_captured(s, slot))
        return FALSE;
    s->defer = RV_DEFER_CHAIN;
    s->defer_a = slot;
    s->defer_b = keep;
    return TRUE;
}

/* the rest of the insert at pos that rv_chain_check took: v into the local
   slot, then the put after the insert, and the value left as a read of the
   local when keep (set_loc) */
static void rv_chain_store(RVPass *s, int pos, int slot, int keep)
{
    int q = pos + 1, r = q + short_opcode_info(s->bc[q]).size;
    rv_store(s, slot);
    rv_push(s, RV_E_SLOT, slot, 0);
    s->pos = q;
#ifdef RV_INJECT
    s->ipos = q;
#endif
    rv_one(s, q);
    if (keep)
        rv_push(s, RV_E_SLOT, slot, 0);
    s->skip_to = r + short_opcode_info(s->bc[r]).size;
}

/* a binary op: add, sub (the result is a number or a string), lt, strict_eq */
static void rv_binop(RVPass *s, int op_rr, int op_rk, int op_kr)
{
    int a, d, i = s->sp - 2;
    RVEnt *eb = &s->st[s->sp - 1];
    d = rv_tslot(s, i);
    if (op_kr >= 0 && s->st[i].kind == RV_E_K && eb->kind != RV_E_K) {
        /* the constant on the left (KADD, KSUB), the result in its temp */
        rv_emit(s, op_kr);
        rv_byte(s, d);
        rv_byte(s, s->st[i].k);
        rv_byte(s, eb->slot);
        rv_throws(s, rv_owned(s, 2));
        s->sp -= 2;
        rv_push(s, RV_E_TEMP, d, 0);
        rv_mark_dst(s, d);
        return;
    }
    a = rv_slot_of(s, i);
    if (eb->kind == RV_E_K) {
        rv_emit(s, op_rk);
        rv_byte(s, d);
        rv_byte(s, a);
        rv_byte(s, eb->k);
    } else {
        rv_emit(s, op_rr);
        rv_byte(s, d);
        rv_byte(s, a);
        rv_byte(s, eb->slot);
    }
    rv_throws(s, rv_owned(s, 2));
    s->sp -= 2;
    rv_push(s, RV_E_TEMP, d, 0);
    rv_mark_dst(s, d);
}

/* CALLS and CALLSD: the last arguments of a call that the call copies into
   its window itself, k of them, at most RV_CALL_COPY_MAX. Each is an entry
   read lazily, a local, an argument or this (RV_E_SLOT): the MOV the call
   stands for would be made right before it, with nothing between, and the
   entry still holds the value of its slot then (rv_before_store copies it
   before a store to the slot, and a slot a closure can write is never read
   lazily, rv_push). The arguments local is copied as rv_materialize copies
   it (lazy_redo). A constant is not taken: telling a slot from a constant
   at each copy costs more than its LOADK saves. */
#define RV_CALL_COPY_MAX 4
static int rv_call_copies(RVPass *s, int first)
{
    int k, i;
    if (unlikely(s->fold))
        return 0;
    for (k = 0, i = s->sp - 1; i >= first && k < RV_CALL_COPY_MAX; i--, k++) {
        const RVEnt *e = &s->st[i];
        if (e->kind != RV_E_SLOT ||
            (unlikely(s->lazy_args) && e->slot == s->lazy_args))
            break;
        if (e->slot >= 0)
            rv_overflow(s); /* a slot of F, below the header */
    }
    return k;
}

/* a call: func and the arguments go into their temps, the window, so that
   the callee's frame starts there. A temp is there already, a local or a
   constant is put there by a MOV or a LOADK, or, when it is among the last
   arguments of a call that is not a method call, a local by the call
   (CALLS, see rv_call_copies). The this of a method call is the entry below func: a
   temp is moved, a local copied, by the call. When a drop or a
   return_undef that no jump reaches follows, the result is dropped by the
   call (CALLD, CALLSD, CALLMD, CALLMLD), and the drop only pops it
   (drop_at). A method call of two whose last argument is the arguments
   local of rv_lazy_args, as f.apply(t, arguments), is CALLMA then CALLM
   or CALLMD: the object below the method in its temp, and the window but
   for that argument, which CALLMA puts there when it does not make the
   call itself (regvm-ops-args.h). */
static void rv_call(RVPass *s, int argc, int method, int tail)
{
    int i, n = argc + (method ? 2 : 1), base = s->sp - n, d, w, k;
    int apply = method && argc == 2 && unlikely(s->lazy_args) &&
        s->st[s->sp - 1].kind == RV_E_SLOT && s->st[s->sp - 1].slot == s->lazy_args;
    int f = method ? base + 1 : base;
    int q = s->pos + short_opcode_info(s->bc[s->pos]).size;
    int drop = !tail && q < s->len && !s->leader[q] &&
        (s->bc[q] == OP_drop || s->bc[q] == OP_return_undef);
    if (argc > 255) {
        /* argc is a byte of the call */
        rv_crafted(s);
        return;
    }
    k = method ? 0 : rv_call_copies(s, base + 1);
    for (i = f; i < s->sp - k - apply; i++)
        rv_materialize(s, i);
    w = rv_tslot(s, f);
    d = rv_tslot(s, base);
    if (apply) {
        rv_materialize(s, base);
        rv_emit(s, RV_CALLMA);
        rv_byte(s, w);
        rv_byte(s, s->lazy_args);
        rv_byte(s, drop);
        rv_throws(s, rv_owned(s, 1));
        s->sp--;
        rv_push(s, RV_E_TEMP, rv_tslot(s, s->sp), 0);
    }
    if (k) {
        rv_emit(s, drop ? RV_CALLSD : RV_CALLS);
        rv_byte(s, w);
        rv_byte(s, argc);
        rv_byte(s, k);
        for (i = s->sp - 1; i >= s->sp - k; i--)
            rv_byte(s, s->st[i].slot); /* the last argument first */
    } else if (!method) {
        rv_emit(s, drop ? RV_CALLD : RV_CALL);
        rv_byte(s, w);
        rv_byte(s, argc);
    } else if (s->st[base].kind == RV_E_SLOT) {
        rv_emit(s, drop ? RV_CALLMLD : RV_CALLML);
        rv_byte(s, s->st[base].slot);
        rv_byte(s, w);
        rv_byte(s, argc);
    } else {
        rv_materialize(s, base);
        rv_emit(s, drop ? RV_CALLMD : RV_CALLM);
        rv_byte(s, w);
        rv_byte(s, argc);
    }
    rv_throws(s, rv_owned(s, n));
    s->sp = base;
    if (tail) {
        /* what a switch or a loop left under the call: freed after it, as
           QuickJS's interpreter frees it with the frame once the call
           returns */
        for (i = 0; i < s->sp; i++) {
            if (s->st[i].kind == RV_E_TEMP) {
                rv_emit(s, RV_FREE);
                rv_byte(s, s->st[i].slot);
            }
        }
        rv_emit_ret(s, 0);
        rv_byte(s, d);
    } else {
        rv_push(s, RV_E_TEMP, d, 0);
        if (drop)
            s->drop_at = q;
    }
}
#elif RV_PART == RV_PART_PASS
    case OP_get_loc: case OP_get_arg:
    case OP_get_loc0: case OP_get_loc1: case OP_get_loc2: case OP_get_loc3:
    case OP_get_arg0: case OP_get_arg1: case OP_get_arg2: case OP_get_arg3:
    case OP_get_loc8:
    case OP_get_loc0_get_field: case OP_get_loc8_get_field:
    case OP_get_arg0_get_field: case OP_get_arg1_get_field:
        /* the fused heads are their read: the get_field after them is read
           next as an instruction of its own */
        slot = rv_local_slot(s, op, p);
        if (unlikely(s->lazy_args) && slot == s->lazy_from) {
            slot = s->lazy_args;
            if (!rv_lazy_fast(s, s->pos)) {
                rv_argmat(s);
                break;
            }
        }
        rv_push(s, RV_E_SLOT, slot, 0);
        break;
    case OP_put_loc: case OP_put_arg:
    case OP_put_loc0: case OP_put_loc1: case OP_put_loc2: case OP_put_loc3:
    case OP_put_arg0: case OP_put_arg1: case OP_put_arg2: case OP_put_arg3:
    case OP_put_loc8:
        rv_store(s, rv_local_slot(s, op, p));
        break;
    case OP_set_loc: case OP_set_arg:
    case OP_set_loc0: case OP_set_loc1: case OP_set_loc2: case OP_set_loc3:
    case OP_set_arg0: case OP_set_arg1: case OP_set_arg2: case OP_set_arg3:
    case OP_set_loc8:
        slot = rv_local_slot(s, op, p);
        rv_store(s, slot);
        rv_push(s, RV_E_SLOT, slot, 0);
        break;
    case OP_push_i32:
        rv_push(s, RV_E_K, 0, rv_k(s, JS_NewInt32(NULL, get_u32(p + 1))));
        break;
    case OP_push_i8:
        rv_push(s, RV_E_K, 0, rv_k(s, JS_NewInt32(NULL, (int8_t)p[1])));
        break;
    case OP_push_i16:
        rv_push(s, RV_E_K, 0, rv_k(s, JS_NewInt32(NULL, (int16_t)get_u16(p + 1))));
        break;
    case OP_push_minus1: case OP_push_0: case OP_push_1: case OP_push_2:
    case OP_push_3: case OP_push_4: case OP_push_5: case OP_push_6: case OP_push_7:
        rv_push(s, RV_E_K, 0, rv_k(s, JS_NewInt32(NULL, op - OP_push_0)));
        break;
    case OP_undefined:
        rv_push(s, RV_E_K, 0, rv_k(s, JS_UNDEFINED));
        break;
    case OP_null:
        rv_push(s, RV_E_K, 0, rv_k(s, JS_NULL));
        break;
    case OP_push_true:
        rv_push(s, RV_E_K, 0, rv_k(s, JS_TRUE));
        break;
    case OP_push_false:
        rv_push(s, RV_E_K, 0, rv_k(s, JS_FALSE));
        break;
    case OP_add:
        if (rv_add_var_ref(s))
            break;
        rv_binop(s, RV_ADD, RV_ADDK, RV_KADD);
        break;
    case OP_sub:
        rv_binop(s, RV_SUB, RV_SUBK, RV_KSUB);
        break;
    case OP_push_atom_value:
        {
            JSAtom atom = get_u32(p + 1);
            JSAtomStruct *as;
            /* an index ("0") has no string: the parser puts it in the
               constants, and rv_operands_ok refused one here */
            if (__JS_AtomIsTaggedInt(atom)) {
                rv_overflow(s);
                break;
            }
            as = s->rt->atom_array[atom];
            rv_push(s, RV_E_K, 0, rv_k(s, JS_MKPTR(as->atom_type == JS_ATOM_TYPE_STRING ?
                                                   JS_TAG_STRING : JS_TAG_SYMBOL, as)));
        }
        break;
    case OP_push_empty_string:
        rv_push(s, RV_E_K, 0, rv_k(s, JS_MKPTR(JS_TAG_STRING,
                                               s->rt->atom_array[JS_ATOM_empty_string])));
        break;
    case OP_push_bigint_i32:
        /* a short BigInt, with no reference count */
        rv_push(s, RV_E_K, 0, rv_k(s, __JS_NewShortBigInt(NULL, (int)get_u32(p + 1))));
        break;
    case OP_push_const8:
        rv_push(s, RV_E_K, 0, rv_k(s, s->b->cpool[p[1]]));
        break;
    case OP_push_const:
        rv_push(s, RV_E_K, 0, rv_k(s, s->b->cpool[get_u32(p + 1)]));
        break;
    case OP_dup:
        {
            static const int8_t m[] = { 0, 0 };
            if (rv_dup_branch(s, pos) || rv_dup_get_field(s, pos))
                break;
            rv_shuffle(s, 1, m, 2);
        }
        break;
    case OP_nip:
        {
            static const int8_t m[] = { 1 };
            rv_shuffle(s, 2, m, 1);
        }
        break;
    case OP_swap:
        {
            static const int8_t m[] = { 1, 0 };
            rv_shuffle(s, 2, m, 2);
        }
        break;
    case OP_insert2: /* obj a -> a obj a */
        {
            static const int8_t m[] = { 1, 0, 1 };
            if (rv_chain_check(s, pos, OP_put_field))
                break;
            rv_shuffle(s, 2, m, 3);
        }
        break;
    case OP_insert3: /* obj prop a -> a obj prop a */
        {
            static const int8_t m[] = { 2, 0, 1, 2 };
            if (rv_chain_check(s, pos, OP_put_array_el))
                break;
            rv_shuffle(s, 3, m, 4);
        }
        break;
    case OP_perm3: /* obj a b -> a obj b */
        {
            static const int8_t m[] = { 1, 0, 2 };
            rv_shuffle(s, 3, m, 3);
        }
        break;
    case OP_rot3r: /* a b x -> x a b */
        {
            static const int8_t m[] = { 2, 0, 1 };
            rv_shuffle(s, 3, m, 3);
        }
        break;
    case OP_inc_loc: case OP_dec_loc:
        slot = rv_local_slot(s, op, p);
        rv_before_store(s, slot);
        /* ToNumeric(x) + 1, not x + 1: INC and DEC (regvm-ops-arith.h)
           with the local as d and a */
        rv_emit(s, op == OP_inc_loc ? RV_INC : RV_DEC);
        rv_byte(s, slot);
        rv_byte(s, slot);
        rv_throws(s, rv_owned(s, 0));
        break;
    case OP_if_false: case OP_if_true: case OP_if_false8: case OP_if_true8:
        {
            int target, jt = op == OP_if_true || op == OP_if_true8;
            if (op == OP_if_false || op == OP_if_true)
                target = pos + 1 + (int32_t)get_u32(p + 1);
            else
                target = pos + 1 + (int8_t)p[1];
            slot = rv_slot_of(s, s->sp - 1);
            rv_block_end(s, s->sp - 1);
            rv_emit(s, jt ? RV_JT : RV_JF);
            rv_byte(s, slot);
            rv_jump_to(s, target);
            rv_jump_throws(s, rv_owned(s, 1), pos, FALSE);
            s->sp--;
        }
        break;
    case OP_goto: case OP_goto8: case OP_goto16:
        {
            int target, br;
            if (op == OP_goto)
                target = pos + 1 + (int32_t)get_u32(p + 1);
            else if (op == OP_goto8)
                target = pos + 1 + (int8_t)p[1];
            else
                target = pos + 1 + (int16_t)get_u16(p + 1);
            br = rv_rotate_branch(s, pos, target);
            if (br > 0) {
                /* the test read again by rv_code after the goto */
                s->defer = RV_DEFER_ROTATE;
                s->defer_a = target;
                s->defer_b = br;
                break;
            }
            rv_block_end(s, s->sp);
            rv_emit(s, RV_GOTO);
            rv_jump_to(s, target);
            rv_throws(s, rv_owned(s, 0));
        }
        break;
    case OP_get_field: case OP_get_length:
        if (op == OP_get_length && rv_is_lazy_args(s, s->sp - 1)) {
            rv_arglen(s);
            break;
        }
        /* a constant ("abc".length) goes to its temp first */
        if (s->st[s->sp - 1].kind == RV_E_K)
            rv_materialize(s, s->sp - 1);
        e = s->st[s->sp - 1];
        d = rv_tslot(s, s->sp - 1);
        rv_emit_getf(s, e.kind == RV_E_TEMP ? RV_GETFT : RV_GETF, d, e.slot,
                     op == OP_get_length ? JS_ATOM_length : get_u32(p + 1));
        rv_throws(s, rv_owned(s, 1));
        s->sp--;
        rv_push(s, RV_E_TEMP, d, 0);
        rv_mark_dst(s, d);
        break;
    case OP_get_field2:
        /* a constant ("a,b".split) goes to its temp first */
        if (s->st[s->sp - 1].kind == RV_E_K)
            rv_materialize(s, s->sp - 1);
        e = s->st[s->sp - 1];
        d = rv_tslot(s, s->sp);
        rv_emit_getf(s, RV_GETF, d, e.slot, get_u32(p + 1));
        rv_throws(s, rv_owned(s, 0));
        rv_push(s, RV_E_TEMP, d, 0);
        rv_mark_dst(s, d);
        break;
    case OP_put_field:
        {
            RVEnt eo, ev;
            int flags = 0;
            /* a constant object ("abc".x = 1) goes to its temp first */
            if (s->st[s->sp - 2].kind == RV_E_K)
                rv_materialize(s, s->sp - 2);
            eo = s->st[s->sp - 2];
            ev = s->st[s->sp - 1];
            if (eo.kind == RV_E_TEMP)
                flags |= RV_PUT_OBJ_TEMP;
            if (ev.kind == RV_E_TEMP)
                flags |= RV_PUT_VAL_TEMP;
            if (ev.kind == RV_E_K)
                flags |= RV_PUT_VAL_K;
            rv_emit(s, RV_PUTF);
            rv_byte(s, eo.slot);
            rv_byte(s, ev.kind == RV_E_K ? ev.k : ev.slot);
            rv_byte(s, flags);
            rv_u32(s, get_u32(p + 1));
            rv_u32(s, RV_GETF_NONE);
            rv_u32(s, 0);
            rv_u32(s, 0);
            rv_u32(s, RV_STEP_NONE);
            rv_u32(s, 0);
            rv_u32(s, 0);
            rv_throws(s, rv_owned(s, 2));
            s->sp -= 2;
        }
        break;
    case OP_get_var_ref0: case OP_get_var_ref1: case OP_get_var_ref2:
    case OP_get_var_ref3: case OP_get_var_ref:
        d = rv_tslot(s, s->sp);
        rv_emit(s, RV_GETVR);
        rv_byte(s, d);
        rv_u16(s, op == OP_get_var_ref ? get_u16(p + 1) : op - OP_get_var_ref0);
        rv_push(s, RV_E_TEMP, d, 0);
        rv_mark_dst(s, d);
        break;
    case OP_push_this:
        /* a sloppy function coerces its this (THISC) */
        if (!(s->b->js_mode & JS_MODE_STRICT))
            rv_thisc(s);
        else
            rv_push(s, RV_E_SLOT, rv_this(s), 0);
        break;
    case OP_call0: case OP_call1: case OP_call2: case OP_call3: case OP_call:
        rv_call(s, rv_old_argc(p, op), 0, 0);
        break;
    case OP_call_method:
        rv_call(s, rv_old_argc(p, op), 1, 0);
        break;
    case OP_tail_call:
        rv_call(s, rv_old_argc(p, op), 0, 1);
        break;
    case OP_tail_call_method:
        rv_call(s, rv_old_argc(p, op), 1, 1);
        break;
    case OP_return_async: /* the end of a generator or async function
                             (regvm-ops-gen.h): a return of its entry frame */
    case OP_return:
        /* what a switch or a loop left under the value: QuickJS's interpreter
           frees it with the frame, here each temp is freed */
        for (i = 0; i < s->sp - 1; i++) {
            if (s->st[i].kind == RV_E_TEMP) {
                rv_emit(s, RV_FREE);
                rv_byte(s, s->st[i].slot);
            }
        }
        e = s->st[s->sp - 1];
        switch (e.kind) {
        case RV_E_TEMP:
            rv_emit_ret(s, 0);
            rv_byte(s, e.slot);
            break;
        case RV_E_SLOT:
            rv_emit_ret(s, 1);
            rv_byte(s, e.slot);
            break;
        case RV_E_K:
            if (rv_kref(s, e.k)) {
                /* RETK does not take a reference */
                rv_materialize(s, s->sp - 1);
                rv_emit_ret(s, 0);
                rv_byte(s, s->st[s->sp - 1].slot);
                break;
            }
            rv_emit_ret(s, 2);
            rv_byte(s, e.k);
            break;
        }
        s->sp = 0;
        break;
    case OP_return_undef:
        /* the top is a result its call dropped (rv_call) */
        if (s->pos == s->drop_at)
            s->sp--;
        for (i = 0; i < s->sp; i++) {
            if (s->st[i].kind == RV_E_TEMP) {
                rv_emit(s, RV_FREE);
                rv_byte(s, s->st[i].slot);
            }
        }
        s->sp = 0;
        rv_emit_ret(s, 3);
        break;
    case OP_drop:
        e = s->st[--s->sp];
        if (s->pos == s->drop_at)
            break; /* freed by its JFND, JTND or call */
        if (e.kind == RV_E_TEMP) {
            rv_emit(s, RV_FREE);
            rv_byte(s, e.slot);
        }
        break;
    case OP_nop:
        rv_emit(s, RV_POLL);
        rv_throws(s, rv_owned(s, 0));
        break;
#elif RV_PART == RV_PART_RUN_FN
/* a + b of two flat strings where JS_ConcatString would give a flat string
   or one of the two, without its calls (JS_ConcatString, then
   JS_ConcatStringInPlace and JS_ConcatString1 of JS_ConcatString2):
   - both of 8 bits, a of 1 to JS_STRING_ROPE_SHORT2_LEN characters and b of
     1 to JS_STRING_ROPE_SHORT_LEN: a grows in place when it has no other
     holder, is no atom, keeps no key and has the room
     (js_concat_string_in_place), else a new string of both is made, as
     JS_ConcatString1 makes it, with the same out of memory error. These are
     most of the adds of a page: Emotion's class names, i18next's keys, the
     strings of tags.
   - b empty: a itself, of any length and width.
   - a empty and b of 1 to JS_STRING_ROPE_SHORT_LEN characters: b itself.
   An empty side is about one add in four on MUI's pages. It is checked
   after the others, so that the copies pay nothing for it. Takes a and b
   and gives 0 with the result in *pa, or -1 on an exception. Gives 1 with
   nothing done for any other pair, a longer string, a wide one or a rope,
   which go to JS_ConcatString. The result goes into a temp, or into a
   variable whose string JS_ConcatStringAppend would not grow
   (js_string_appends_into): for such a variable js_add_string_into calls
   JS_ConcatString too. */
static force_inline __exception int rv_concat8(JSContext *ctx, JSValue *pa, JSValue b)
{
    JSValue a = *pa;
    JSString *p1, *p2, *p;
    uint32_t l1, l2;

    if (JS_VALUE_GET_TAG(a) != JS_TAG_STRING || JS_VALUE_GET_TAG(b) != JS_TAG_STRING)
        return 1;
    p1 = JS_VALUE_GET_STRING(a);
    p2 = JS_VALUE_GET_STRING(b);
    l1 = p1->len;
    l2 = p2->len;
    if ((p1->is_wide_char | p2->is_wide_char) ||
        l1 - 1u >= (uint32_t)JS_STRING_ROPE_SHORT2_LEN ||
        l2 - 1u >= (uint32_t)JS_STRING_ROPE_SHORT_LEN) {
        /* the order of JS_ConcatString: an empty b first, then an empty a */
        if (l2 == 0) {
            JS_FreeValue(ctx, b);
            return 0;
        }
        if (l1 == 0 && l2 <= JS_STRING_ROPE_SHORT_LEN) {
            JS_FreeValue(ctx, a);
            *pa = b;
            return 0;
        }
        return 1;
    }
    if (js_concat_string_in_place(ctx, p1, b, 1)) {
        JS_FreeValue(ctx, b);
        return 0;
    }
    p = js_alloc_string(ctx, l1 + l2, 0);
    if (unlikely(!p)) {
        JS_FreeValue(ctx, a);
        JS_FreeValue(ctx, b);
        return -1;
    }
    memcpy(p->u.str8, p1->u.str8, l1);
    memcpy(p->u.str8 + l1, p2->u.str8, l2);
    p->u.str8[l1 + l2] = '\0';
    JS_FreeValue(ctx, a);
    JS_FreeValue(ctx, b);
    *pa = JS_MKPTR(JS_TAG_STRING, p);
    return 0;
}

/* add of two strings or ropes, ip at d a b, k as for rv_binop_slow (1 a
   constant b, 2 a constant a): what rv_binop_slow does for them, without
   its decode of the op and the operands. Both are primitive strings, so the
   add runs no code of the script. Returns 1 when a or b is not a string,
   with nothing done, for rv_binop_slow, called after it and not from it so
   that a conversion that calls back into the script costs no more stack.
   Else 0, or -1 on an exception. The loop checks the tag of one operand
   before the call, so that an add of a number and something else does not
   pay it, and this checks both. rv_add_str_k is its body for one k. */
static force_inline __exception int rv_add_str_k(JSContext *ctx, JSValue *F, const uint8_t *ip, int k)
{
    int d = (int8_t)ip[0];
    JSValue a, b;
    a = (k & 2) ? ((RVHeader *)F)->k[ip[1]] : F[(int8_t)ip[1]];
    b = (k & 1) ? ((RVHeader *)F)->k[ip[2]] : F[(int8_t)ip[2]];
    if (!JS_IsString(a) || !JS_IsString(b))
        return 1;
    /* taken as rv_binop_slow takes them: a temp moved, a local, an
       argument or a constant copied */
    if ((k & 2) || !rv_is_temp(F, (int8_t)ip[1]))
        JS_DupValue(ctx, a);
    if ((k & 1) || !rv_is_temp(F, (int8_t)ip[2]))
        JS_DupValue(ctx, b);
    if (RV_INJ_HIT(ctx)) {
        JS_FreeValue(ctx, a);
        JS_FreeValue(ctx, b);
        return -1;
    }
    /* into a local or an argument, the string of d grows in place when it
       is the left operand, as js_add_string_into grows it. Every other add
       goes as an add into a temp. */
    if (!rv_is_temp(F, d) && js_string_appends_into(a, &F[d])) {
        a = JS_ConcatStringAppend(ctx, a, b, TRUE);
    } else {
        int n = rv_concat8(ctx, &a, b);
        if (n < 0)
            return -1;
        if (n > 0)
            a = JS_ConcatString(ctx, a, b);
    }
    if (JS_IsException(a))
        return -1;
    rv_put(ctx, F, d, a);
    return 0;
}

static no_inline __exception int rv_add_str(JSContext *ctx, JSValue *F, const uint8_t *ip, int k)
{
    if (k == 0)
        return rv_add_str_k(ctx, F, ip, 0);
    if (k == 1)
        return rv_add_str_k(ctx, F, ip, 1);
    return rv_add_str_k(ctx, F, ip, 2);
}

/* the slow side of add, sub and the compares, ip at the operands: d a b,
   or d a k when k has 1, d k b when it has 2 (KADD, KSUB), a idx16 of a
   var ref when it has 4 (JSEQVF). Stores the result for arith, returns 0
   or 1 for a compare, -1 on an exception. For a compare and branch, d is
   absent. */
static no_inline __exception int rv_binop_slow(JSContext *ctx, JSValue *F, const uint8_t *ip,
                                   int op, int k, BOOL has_d)
{
    JSValue ops[2];
    int d = 0, res;
    if (has_d)
        d = (int8_t)*ip++;
    if (k & 2)
        ops[0] = JS_DupValue(ctx, ((RVHeader *)F)->k[ip[0]]);
    else
        ops[0] = rv_take(ctx, F, (int8_t)ip[0]);
    if (k & 4)
        ops[1] = JS_DupValue(ctx, *RV_VREF(F, get_u16(ip + 1))->pvalue);
    else if (k & 1)
        ops[1] = JS_DupValue(ctx, ((RVHeader *)F)->k[ip[1]]);
    else
        ops[1] = rv_take(ctx, F, (int8_t)ip[1]);
    switch (op) {
    case OP_add:
    case OP_sub:
        {
            uint32_t t1 = JS_VALUE_GET_TAG(ops[0]), t2 = JS_VALUE_GET_TAG(ops[1]);
            if (!RV_INJ_ARMED &&
                (t1 == JS_TAG_INT || JS_TAG_IS_FLOAT64(t1)) &&
                (t2 == JS_TAG_INT || JS_TAG_IS_FLOAT64(t2))) {
                double d1 = t1 == JS_TAG_INT ? JS_VALUE_GET_INT(ops[0]) : JS_VALUE_GET_FLOAT64(ops[0]);
                double d2 = t2 == JS_TAG_INT ? JS_VALUE_GET_INT(ops[1]) : JS_VALUE_GET_FLOAT64(ops[1]);
                ops[0] = __JS_NewFloat64(ctx, op == OP_add ? d1 + d2 : d1 - d2);
            } else if (op == OP_add) {
                if (RV_INJ_HIT(ctx))
                    goto fail;
                if (JS_IsString(ops[0]) && JS_IsString(ops[1])) {
                    /* as QuickJS's OP_add: into a local or an
                       argument (d below 0, ADDL and ADDKL), the string of
                       d grows in place when it is the left operand. The
                       add handlers send two strings to rv_add_str, which
                       does the same, before they come here. */
                    if (has_d && !rv_is_temp(F, d))
                        ops[0] = js_add_string_into(ctx, ops[0], ops[1], &F[d]);
                    else
                        ops[0] = JS_ConcatString(ctx, ops[0], ops[1]);
                    if (JS_IsException(ops[0]))
                        return -1;
                } else if (js_add_slow(ctx, ops + 2)) {
                    goto fail;
                }
            } else {
                if (RV_INJ_HIT(ctx) || js_binary_arith_slow(ctx, ops + 2, op))
                    goto fail;
            }
            rv_put(ctx, F, d, ops[0]);
            return 0;
        }
    case OP_lt: case OP_lte: case OP_gt: case OP_gte:
        if (RV_INJ_HIT(ctx) || js_relational_slow(ctx, ops + 2, op))
            goto fail;
        break;
    case OP_eq: case OP_neq:
        if (RV_INJ_HIT(ctx) || js_eq_slow(ctx, ops + 2, op == OP_neq))
            goto fail;
        break;
    case OP_strict_eq: case OP_strict_neq:
        if (RV_INJ_HIT(ctx) || js_strict_eq_slow(ctx, ops + 2, op == OP_strict_neq))
            goto fail;
        break;
    default:
        abort();
    }
    res = JS_VALUE_GET_BOOL(ops[0]);
    if (has_d)
        rv_put(ctx, F, d, ops[0]);
    return res;
 fail:
    JS_FreeValue(ctx, ops[0]);
    JS_FreeValue(ctx, ops[1]);
    return -1;
}

/* the truth of a branch operand that is not an int or a bool: a temp is
   freed, a local or an argument read where it is (the truth runs no
   code) */
static no_inline __exception int rv_tobool_slow(JSContext *ctx, JSValue *F, int slot)
{
    if (rv_is_temp(F, slot))
        return JS_ToBoolFree(ctx, F[slot]);
    return JS_ToBool(ctx, F[slot]);
}

/* The truth of an object operand of a branch or of !, in the handler: true
   but for an object with [[IsHTMLDDA]], as js_to_bool gives it. A temp
   gives back its reference when it is not the last one, which frees
   nothing, so no call is made. The last reference of a temp, and any value
   that is not an object, go to rv_tobool_slow, which frees what it must.
   Objects are half to two thirds of the truth tests of a page that are not
   of an int or a bool. Gives 1 with the truth in res, else 0. */
#define RV_TRUTH_OBJ(v, slot, res)                                      \
    (JS_VALUE_GET_TAG(v) == JS_TAG_OBJECT &&                            \
     (!rv_is_temp(F, slot) ||                                           \
      __js_rc(JS_VALUE_GET_OBJ(v))->ref_count > 1) &&                   \
     ((res) = !JS_VALUE_GET_OBJ(v)->is_HTMLDDA,                         \
      rv_is_temp(F, slot) ?                                             \
      (void)__js_rc(JS_VALUE_GET_OBJ(v))->ref_count-- : (void)0, 1))

/* the length of a string or a rope, or -1 for any other value */
static inline int rv_str_length(JSValueConst v)
{
    if (JS_VALUE_GET_TAG(v) == JS_TAG_STRING)
        return JS_VALUE_GET_STRING(v)->len;
    if (JS_VALUE_GET_TAG(v) == JS_TAG_STRING_ROPE)
        return JS_VALUE_GET_STRING_ROPE(v)->len;
    return -1;
}

/* the cache of a read of a name at ip (RV_GETFIELD) after the lookup from
   the object p0 found the data property prs of the object p: its slot and
   0 when p is p0, its slot and the id of the shape of p0 when p is the
   prototype of p0 and that shape is in the shape hash table (an id names
   its prototype, keys and flags, so that p0 has no such key of its own),
   p0 is not exotic and the ids never ran out. Else the cache stays. An
   exotic p0 is kept when goasm_field_goes_on says its lookup of the key
   goes on to the prototype as for a plain object: an array or an arguments
   object with fast elements read by a key that is not an index, whose own
   keys of that kind are all in its shape (a method of Array.prototype). The
   hit makes the same test on the object it reads, since a shape id does not
   name the class. */
static force_inline void rv_getf_keep(JSContext *ctx, const uint8_t *ip, JSObject *p0,
                                      JSObject *p, JSShapeProperty *prs)
{
    uint32_t id;

    if (p == p0) {
        id = 0;
    } else {
        if (p != p0->shape->proto ||
            (p0->is_exotic && !goasm_field_goes_on(p0, prs->atom)) ||
            ctx->rv_renumbered)
            return;
        id = p0->shape->id;
        if (id == 0)
            return;
    }
    put_u32((uint8_t *)ip + 6, prs - get_shape_prop(p->shape));
    put_u32((uint8_t *)ip + 10, id);
}

/* the slow side of get_field: an object operand that is a temp is freed */
static no_inline __exception int rv_getf_slow(JSContext *ctx, JSValue *F, const uint8_t *ip,
                                  BOOL temp)
{
    JSValue obj = F[(int8_t)ip[1]], val;
    if (RV_INJ_HIT(ctx))
        val = JS_EXCEPTION;
    else
        val = JS_GetPropertyInternal(ctx, obj, get_u32(ip + 2), obj, 0);
    if (temp)
        JS_FreeValue(ctx, obj);
    if (JS_IsException(val))
        return -1;
    rv_put(ctx, F, (int8_t)ip[0], val);
    return 0;
}

/* The property of the store o[atom] = v when JS_SetPropertyInternal(ctx, o,
   atom, v, o, flags) would only write a value, whatever flags is: 1 with
   *ppr the own writable data property of p, 2 with *ppr the property that
   add_property just added to p (its value not set yet), as the generic path
   adds it when no object of the chain has the key, or has it only as a
   writable data property. 0 for anything else, with nothing done: an exotic
   p (an Array, a typed array, arguments, a String object, a Proxy, a module
   namespace) or the global object, an own property that is an accessor, read
   only, made on first use, a closure variable or the length of an array, a
   key that an object of the chain has as anything but a writable data
   property (a setter runs, a read-only key fails, a property made on first
   use is made), an exotic object on the chain that is not a fast array of a
   kind a name passes (a typed array reads a key like "-0" as a number, a
   Proxy has traps), and a p that is not extensible. -1 when add_property
   failed, with its error pending (no memory, or too many properties) and
   p as it was. atom is not an index. No code runs and nothing is freed. rv_put_atom_new is the
   part after the own property of p: p is not exotic, not the global object
   and has no own property atom. */
static force_inline __exception int rv_put_atom_new(JSContext *ctx, JSObject *p, JSAtom atom,
                                        JSProperty **ppr)
{
    JSObject *q;
    JSProperty *pr;
    JSShapeProperty *prs;

    for (q = p->shape->proto; q; q = q->shape->proto) {
        prs = find_own_property(&pr, q, atom);
        if (prs) {
            if ((prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE)) != JS_PROP_WRITABLE)
                return 0;
            break;
        }
        if (unlikely(q->is_exotic) && !goasm_field_goes_on(q, atom))
            return 0;
    }
    if (unlikely(!p->extensible))
        return 0;
    pr = add_property(ctx, p, atom, JS_PROP_C_W_E);
    if (unlikely(!pr))
        return -1;
    *ppr = pr;
    return 2;
}

static force_inline __exception int rv_put_atom_prop(JSContext *ctx, JSObject *p, JSAtom atom,
                                         JSProperty **ppr)
{
    JSProperty *pr;
    JSShapeProperty *prs;

    if (unlikely(p->is_exotic) || p->class_id == JS_CLASS_GLOBAL_OBJECT)
        return 0;
    prs = find_own_property(&pr, p, atom);
    if (prs) {
        if ((prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE | JS_PROP_LENGTH)) != JS_PROP_WRITABLE)
            return 0;
        *ppr = pr;
        return 1;
    }
    return rv_put_atom_new(ctx, p, atom, ppr);
}

/* PUTF, ip at o v flags atom, when the loop found that the object p in o
   has no own property atom: the key is added as rv_put_atom_new adds it,
   as rv_putel_atom does for PUTEL. 1 when done, with v taken and a temp o
   freed as rv_putf_slow does, 0 with nothing done, which rv_putf_slow then
   does from the start, -1 when add_property failed, with v and a temp o
   freed as when rv_putf_slow fails. The loop calls it after RV_SYNC_TOP,
   and only for an object with no such own property, so that a store that
   cannot be an add (the length of an array, a setter of the object) does
   not pay the call. It is a function of its own, so that rv_putf_slow, on
   whose frame a setter runs, stays as it was. */
static no_inline int rv_putf_atom(JSContext *ctx, JSValue *F, const uint8_t *ip,
                                  JSObject *p)
{
    int flags = ip[2], r;
    JSAtom atom = get_u32(ip + 3);
    JSProperty *pr;
    JSShape *sh0 = p->shape;
    uint32_t id0 = sh0->id, ep = ctx->rt->shape_step_epoch;

    if (unlikely(p->is_exotic) || p->class_id == JS_CLASS_GLOBAL_OBJECT ||
        __JS_AtomIsTaggedInt(atom))
        return 0;
    r = rv_put_atom_new(ctx, p, atom, &pr);
    if (r == 0)
        return 0;
    if (r > 0) {
        /* the step for the next object of the id of sh0 (RV_PUTF): not a
           shape that grew in place (the same shape, of another id now), and
           only shapes of the table, which keep their keys while they have
           their id. sh0 may be freed: only its address is compared. */
        JSShape *sh1 = p->shape;
        if (id0 != 0 && sh1 != sh0 && sh1->is_hashed &&
            ep == ctx->rt->shape_step_epoch && ep != JS_STEP_EPOCH_DEAD) {
            uint8_t *w = (uint8_t *)ip;
            put_u32(w + 11, id0);
            put_u32(w + 15, sh1->id);
            put_u32(w + 19, ep);
            put_u64(w + 23, (uintptr_t)sh1);
            sh1->step_kept = TRUE;
        }
        if (flags & RV_PUT_VAL_K)
            pr->u.value = JS_DupValue(ctx, ((RVHeader *)F)->k[ip[1]]);
        else if (flags & RV_PUT_VAL_TEMP)
            pr->u.value = F[(int8_t)ip[1]];
        else
            pr->u.value = JS_DupValue(ctx, F[(int8_t)ip[1]]);
    } else if (flags & RV_PUT_VAL_TEMP) {
        JS_FreeValue(ctx, F[(int8_t)ip[1]]);
    }
    if (flags & RV_PUT_OBJ_TEMP)
        JS_FreeValue(ctx, F[(int8_t)ip[0]]);
    return r < 0 ? -1 : 1;
}

/* PUTF, ip at o v flags atom ..., takes the step sh1 the site keeps for the
   object p in o, whose properties must move: their array is not the size
   sh1 has room for, or they are in the block of p. This is what the path of
   add_property that finds sh1 does. 1 when done, with v taken and a temp o
   freed, -1 when there is no memory for the properties, with v and a temp o
   freed as when rv_putf_slow fails and p as it was. The site holds no
   reference to sh1, and the shape cache may hold the only one, which the
   request for the properties lets go when the heap refuses it
   (js_shape_cache_drop): as add_property does, the reference of p is taken
   before the request, so that sh1 is not freed under it
   (test_shape_drop_in_step in engine/test/unit-white.c). */
static no_inline __exception int rv_putf_step(JSContext *ctx, JSValue *F, const uint8_t *ip,
                                  JSObject *p, JSShape *sh1)
{
    int flags = ip[2];
    JSShape *sh = p->shape;
    JSProperty *pr;
    BOOL fit = js_props_fit(ctx, p, sh1->prop_size);

    if (js_props_inline(p) && !fit)
        sh->inline_grew = TRUE;
    js_dup_shape(sh1);
    if (sh1->prop_size != sh->prop_size && !fit) {
        JSProperty *new_prop = js_resize_prop(ctx, p, sh->prop_count, sh1->prop_size);
        if (!new_prop) {
            js_free_shape(ctx->rt, sh1);
            if (flags & RV_PUT_VAL_TEMP)
                JS_FreeValue(ctx, F[(int8_t)ip[1]]);
            if (flags & RV_PUT_OBJ_TEMP)
                JS_FreeValue(ctx, F[(int8_t)ip[0]]);
            return -1;
        }
        p->prop = new_prop;
    }
    js_shape_found(ctx);
    p->shape = sh1;
    js_shape_release(ctx, sh1, sh);
    pr = &p->prop[sh1->prop_count - 1];
    if (flags & RV_PUT_VAL_K)
        pr->u.value = JS_DupValue(ctx, ((RVHeader *)F)->k[ip[1]]);
    else if (flags & RV_PUT_VAL_TEMP)
        pr->u.value = F[(int8_t)ip[1]];
    else
        pr->u.value = JS_DupValue(ctx, F[(int8_t)ip[1]]);
    if (flags & RV_PUT_OBJ_TEMP)
        JS_FreeValue(ctx, F[(int8_t)ip[0]]);
    return 1;
}

static no_inline __exception int rv_putf_slow(JSContext *ctx, JSValue *F, const uint8_t *ip)
{
    int flags = ip[2], ret;
    JSValue obj = F[(int8_t)ip[0]], val;
    if (flags & RV_PUT_VAL_K)
        val = JS_DupValue(ctx, ((RVHeader *)F)->k[ip[1]]);
    else if (flags & RV_PUT_VAL_TEMP)
        val = F[(int8_t)ip[1]];
    else
        val = JS_DupValue(ctx, F[(int8_t)ip[1]]);
    if (RV_INJ_HIT(ctx)) {
        /* JS_SetPropertyInternal takes the value when it fails too */
        JS_FreeValue(ctx, val);
        ret = -1;
    } else {
        ret = JS_SetPropertyInternal(ctx, obj, get_u32(ip + 3), val, obj,
                                     rv_throw_flags(F));
    }
    if (flags & RV_PUT_OBJ_TEMP)
        JS_FreeValue(ctx, obj);
    return ret < 0 ? -1 : 0;
}

/* What js_call_c_direct does before it calls the C function, for an answer
   of rv_fast_call, in its order: 1 when the call would go through
   JS_CallInternal instead (no level of call depth left, or not the stack
   for it, measured from here, which is deeper than the loop, so this side
   gives up first): the call is made, and throws as before. Else the count
   of a poll and the read of the interrupt flag: -1 when the call stops there
   (interrupted thrown, or an uncatchable exception pending), 0 to answer. */
static force_inline __exception int rv_fast_enter(JSContext *ctx)
{
    JSRuntime *rt = ctx->rt;

    if (unlikely(rt->call_depth >= rt->max_call_depth ||
                 js_stack_short(rt, rt->call_frame)))
        return 1;
    poll_count(POLL_WEIGHT);
    if (js_poll_interrupts(ctx))
        return -1;
    if (unlikely(js_uncatchable_pending(rt)))
        return -1;
    return 0;
}

/* The built-ins of rv_fast_kind other than call and charCodeAt, for
   rv_fast_call. Each is answered as the call is made by
   js_call_c_direct, with the C function's work done here: first the answer
   is found, which reads no flag, runs no script, throws nothing and changes
   nothing that can be seen, and gives up (JS_UNINITIALIZED) where the C
   function would do more. Then the steps of js_call_c_direct before the C
   function, in its order (rv_fast_enter): the same count of a poll, the same
   read of the interrupt flag, and the call made instead when it would go
   through JS_CallInternal. So a stop ends a loop of such calls where it ended
   it before, an exception comes only from the call that is made, with its
   stack and message, and the depth a recursion reaches is the same. */
static no_inline JSValue rv_fast_builtin(JSContext *ctx, JSValueConst *W,
                                         int n, JSValueConst this_v)
{
    JSObject *f = JS_VALUE_GET_OBJ(W[0]);
    JSValue ret;
    uint32_t idx;
    int r;

    switch (f->rv_fast) {
    case RV_FAST_CLZ32:
        /* a number, or a value ToUint32 takes without a script */
        if (n < 1 || !(JS_VALUE_GET_TAG(W[1]) == JS_TAG_INT ||
                       JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(W[1]))))
            break;
        JS_ToUint32(ctx, &idx, W[1]);
        ret = JS_NewInt32(ctx, idx == 0 ? 32 : clz32(idx));
        goto answer;
    case RV_FAST_MAP_HAS:
    case RV_FAST_MAP_GET:
        ret = js_map_has_fast(ctx, this_v, n, W + 1, f->u.cfunc.magic,
                              f->rv_fast == RV_FAST_MAP_GET);
        if (JS_IsUninitialized(ret))
            break;
        goto answer;
    case RV_FAST_IS_ARRAY:
        /* JS_IsArray, but a proxy, which can be revoked, takes the call */
        if (n < 1 || JS_VALUE_GET_TAG(W[1]) != JS_TAG_OBJECT) {
            ret = JS_FALSE;
        } else {
            idx = JS_VALUE_GET_OBJ(W[1])->class_id;
            if (idx == JS_CLASS_PROXY)
                break;
            ret = JS_NewBool(ctx, idx == JS_CLASS_ARRAY);
        }
        goto answer;
    case RV_FAST_INCLUDES:
    case RV_FAST_INDEX_OF:
        {
            int64_t k = js_array_find_quiet(ctx, this_v, n, W + 1,
                                            f->rv_fast == RV_FAST_INCLUDES);
            if (k == -2)
                break;
            ret = f->rv_fast == RV_FAST_INCLUDES ? JS_NewBool(ctx, k >= 0) :
                JS_NewInt64(ctx, k);
        }
        goto answer;
    case RV_FAST_STR_INDEX_OF:
    case RV_FAST_STR_INCLUDES:
        r = js_string_find_quiet(this_v, n, W + 1,
                                 f->rv_fast == RV_FAST_STR_INDEX_OF ? 0 :
                                 f->u.cfunc.magic + 1);
        if (r == -2)
            break;
        ret = f->rv_fast == RV_FAST_STR_INDEX_OF ? JS_NewInt32(ctx, r) :
            JS_NewBool(ctx, r);
        goto answer;
    case RV_FAST_HAS_OWN:
        /* the object is converted first, then the key: neither runs or
           throws for what js_has_own_quiet answers */
        if (n < 2)
            break;
        ret = js_has_own_quiet(ctx->rt, W[1], W[2]);
        if (JS_IsUninitialized(ret))
            break;
        goto answer;
    case RV_FAST_HAS_OWN_PROPERTY:
        if (n < 1)
            break;
        ret = js_has_own_quiet(ctx->rt, this_v, W[1]);
        if (JS_IsUninitialized(ret))
            break;
        goto answer;
    case RV_FAST_STRING:
        /* String(s) of a string is s (JS_ToString). A call does not come
           here with new */
        if (n < 1 || JS_VALUE_GET_TAG(W[1]) != JS_TAG_STRING)
            break;
        ret = JS_DupValue(ctx, W[1]);
        goto answer;
    case RV_FAST_PUSH:
        {
            /* the elements are added after the checks, when they fit in
               the room of the array. Else the checks are made, and the
               call after them as js_call_c_direct makes it: push grows the
               array, or throws, as before */
            JSObject *a = js_array_push_room(ctx, this_v, n);
            if (!a)
                break;
            r = rv_fast_enter(ctx);
            if (unlikely(r != 0))
                return r > 0 ? JS_UNINITIALIZED : JS_EXCEPTION;
            if (unlikely(a->u.array.count + n > a->u.array.u1.size))
                return js_call_c_counted(ctx, W[0], this_v, n, W + 1);
            return js_array_push_add(ctx, a, n, W + 1);
        }
    }
    return JS_UNINITIALIZED;
 answer:
    r = rv_fast_enter(ctx);
    if (likely(r == 0))
        return ret;
    JS_FreeValue(ctx, ret);
    return r > 0 ? JS_UNINITIALIZED : JS_EXCEPTION;
}

/* A call out of the loop of a C function that JS_NewCFunction3 marked
   (JSObject.rv_fast), answered here with what the C function returns, when
   its this and arguments are of the kinds for which it runs no script,
   throws nothing and allocates nothing. Returns the result, or
   JS_UNINITIALIZED to make the call, which gives the same result in the
   other cases.
   Function.prototype.call: hasOwnProperty.call(o, k), js_has_own_call.
   String.prototype.charCodeAt of a string, or of a rope that a call before
   made flat (js_linearize_string_rope keeps the flat string in it), at an
   index that is an int: the code unit at the index, NaN out of range. It
   needs none of what a call does: no level of call depth (a recursion
   through it only goes deeper), no count of a poll (the instructions of
   the loop around it are counted, see check_polls). Of the checks of a
   call only the one of an uncatchable exception pending stays, which makes
   the call fail.
   The other built-ins are answered in a function of their own,
   rv_fast_builtin, which the loop calls through rv_fast_fns: in one
   function, charCodeAt took 12 instructions more a call on arm64, and a
   call from one to the other cost the built-ins about 35. */
static no_inline JSValue rv_fast_call(JSContext *ctx, JSValueConst *W, int n,
                                      JSValueConst this_v)
{
    JSString *p;
    uint32_t idx;

    switch (JS_VALUE_GET_OBJ(W[0])->rv_fast) {
    case RV_FAST_CALL:
        return js_has_own_call(ctx, this_v, W + 1, n);
    case RV_FAST_CHAR_CODE_AT:
        /* the call fails while an uncatchable exception is pending
           (js_call_checks), so the code after it does not run */
        if (n < 1 || JS_VALUE_GET_TAG(W[1]) != JS_TAG_INT ||
            unlikely(js_uncatchable_pending(ctx->rt)))
            break;
        if (JS_VALUE_GET_TAG(this_v) == JS_TAG_STRING) {
            p = JS_VALUE_GET_STRING(this_v);
        } else if (JS_VALUE_GET_TAG(this_v) == JS_TAG_STRING_ROPE) {
            uint32_t from, to;
            p = js_string_part(this_v, &from, &to);
            if (!p)
                break;
            js_part_read_of(this_v);
            idx = JS_VALUE_GET_INT(W[1]);
            return idx >= to - from ? JS_NAN : JS_NewInt32(ctx, string_get(p, from + idx));
        } else {
            break;
        }
        idx = JS_VALUE_GET_INT(W[1]);
        if (idx >= p->len)
            return JS_NAN;
        return JS_NewInt32(ctx, string_get(p, idx));
    }
    return JS_UNINITIALIZED;
}

/* exec and test of a regexp: the call made here, when its argument is a string
   and lastIndex an int, so that it runs no script, with the frame that an
   exception of it shows. quiet: nobody sees more of the result than whether it
   is null, as for test, and for exec when the instruction drops the result: no
   array is made. */
static force_inline JSValue rv_fast_regexp(JSContext *ctx, JSValueConst *W, int n,
                                           JSValueConst this_v, BOOL quiet)
{
    JSRuntime *rt = ctx->rt;
    JSObject *f = JS_VALUE_GET_OBJ(W[0]), *p;
    JSStackFrame sf_s, *sf = &sf_s;
    JSValue ret;
    BOOL test = f->rv_fast == RV_FAST_REGEXP_TEST;
    uint32_t from, to;
    int r;

    if (n < 1 || (JS_VALUE_GET_TAG(W[1]) != JS_TAG_STRING &&
                  (JS_VALUE_GET_TAG(W[1]) != JS_TAG_STRING_ROPE || !js_string_part(W[1], &from, &to))) ||
        JS_VALUE_GET_TAG(this_v) != JS_TAG_OBJECT || f->u.cfunc.realm != ctx)
        return JS_UNINITIALIZED;
    p = JS_VALUE_GET_OBJ(this_v);
    if (p->class_id != JS_CLASS_REGEXP ||
        JS_VALUE_GET_TAG(p->prop[0].u.value) != JS_TAG_INT ||
        (test && !js_is_standard_regexp(ctx, this_v)))
        return JS_UNINITIALIZED;
    r = rv_fast_enter(ctx);
    if (unlikely(r != 0))
        return r > 0 ? JS_UNINITIALIZED : JS_EXCEPTION;
    rt->call_depth++;
    sf->prev_frame = rt->current_stack_frame;
    rt->current_stack_frame = sf;
    sf->js_mode = 0;
    sf->cur_func = W[0];
    sf->arg_count = n;
    sf->arg_buf = (JSValue *)W + 1;
    if (quiet | test)
        ret = js_regexp_test_string(ctx, this_v, W[1]);
    else
        ret = js_regexp_exec2(ctx, this_v, W[1], FALSE);
    rt->current_stack_frame = sf->prev_frame;
    js_call_leave(rt);
    if (test && !JS_IsException(ret))
        ret = JS_NewBool(ctx, !JS_IsNull(ret));
    return ret;
}

static no_inline JSValue rv_fast_regexp_call(JSContext *ctx, JSValueConst *W, int n,
                                             JSValueConst this_v)
{
    return rv_fast_regexp(ctx, W, n, this_v, FALSE);
}

static no_inline JSValue rv_fast_regexp_drop(JSContext *ctx, JSValueConst *W, int n,
                                             JSValueConst this_v)
{
    return rv_fast_regexp(ctx, W, n, this_v, TRUE);
}

/* String.prototype.replace of a string by a regexp and a string, when no
   script can see its steps (js_regexp_replace_direct), with a frame as above */
static no_inline JSValue rv_fast_replace(JSContext *ctx, JSValueConst *W, int n,
                                         JSValueConst this_v)
{
    JSRuntime *rt = ctx->rt;
    JSStackFrame sf_s, *sf = &sf_s;
    JSValue ret;
    int r;

    if (n < 2 || JS_VALUE_GET_TAG(this_v) != JS_TAG_STRING ||
        JS_VALUE_GET_TAG(W[2]) != JS_TAG_STRING || JS_VALUE_GET_TAG(W[1]) != JS_TAG_OBJECT ||
        JS_VALUE_GET_OBJ(W[1])->class_id != JS_CLASS_REGEXP ||
        JS_VALUE_GET_OBJ(W[0])->u.cfunc.realm != ctx)
        return JS_UNINITIALIZED;
    r = rv_fast_enter(ctx);
    if (unlikely(r != 0))
        return r > 0 ? JS_UNINITIALIZED : JS_EXCEPTION;
    rt->call_depth++;
    sf->prev_frame = rt->current_stack_frame;
    rt->current_stack_frame = sf;
    sf->js_mode = 0;
    sf->cur_func = W[0];
    sf->arg_count = n;
    sf->arg_buf = (JSValue *)W + 1;
    ret = js_regexp_replace_direct(ctx, W[1], this_v, W[2]);
    rt->current_stack_frame = sf->prev_frame;
    js_call_leave(rt);
    /* not done here: the call, after the checks made above, as push makes it */
    if (unlikely(JS_IsUndefined(ret)))
        return js_call_c_counted(ctx, W[0], this_v, n, W + 1);
    return ret;
}

/* The function that answers each kind of JSObject.rv_fast, called from the
   one call site of RV_CALL_OUT. RV_FAST_NONE never comes here.
   rv_fast_drop_fns is for the calls whose result is dropped. */
typedef JSValue RVFastFn(JSContext *ctx, JSValueConst *W, int n, JSValueConst this_v);
static RVFastFn *const rv_fast_fns[RV_FAST_COUNT] = {
    [RV_FAST_CALL] = rv_fast_call,
    [RV_FAST_CHAR_CODE_AT] = rv_fast_call,
    [RV_FAST_CLZ32 ... RV_FAST_STRING] = rv_fast_builtin,
    [RV_FAST_REGEXP_EXEC] = rv_fast_regexp_call,
    [RV_FAST_REGEXP_TEST] = rv_fast_regexp_call,
    [RV_FAST_STR_REPLACE] = rv_fast_replace,
};
static RVFastFn *const rv_fast_drop_fns[RV_FAST_COUNT] = {
    [RV_FAST_CALL] = rv_fast_call,
    [RV_FAST_CHAR_CODE_AT] = rv_fast_call,
    [RV_FAST_CLZ32 ... RV_FAST_STRING] = rv_fast_builtin,
    [RV_FAST_REGEXP_EXEC] = rv_fast_regexp_drop,
    [RV_FAST_REGEXP_TEST] = rv_fast_regexp_drop,
    [RV_FAST_STR_REPLACE] = rv_fast_replace,
};
_Static_assert(RV_FAST_REGEXP_EXEC == RV_FAST_STRING + 1 &&
               RV_FAST_COUNT == RV_FAST_STR_REPLACE + 1, "a kind without its function");

/* CALLS w argc k s1 .. sk: the last k arguments of the call copied with a
   reference from the slots s1 .. sk of F, s1 into the last one, w + argc,
   s2 into the one before it, and so on. Unrolled, not a loop, and one test
   for the most common call, k = 1: each copy is the work of a MOV without
   its dispatch. */
static force_inline void rv_call_copy(JSContext *ctx, JSValue *F,
                                      const uint8_t *ip)
{
    JSValue *E = F + (int8_t)ip[0] + ip[1];
    int k = ip[2];
    E[0] = JS_DupValue(ctx, F[(int8_t)ip[3]]);
    if (k >= 2) {
        E[-1] = JS_DupValue(ctx, F[(int8_t)ip[4]]);
        if (k >= 3) {
            E[-2] = JS_DupValue(ctx, F[(int8_t)ip[5]]);
            if (k >= 4)
                E[-3] = JS_DupValue(ctx, F[(int8_t)ip[6]]);
        }
    }
}

/* TRUE when a call of f from the loop is one rv_unwrap_call takes apart:
   a bound function, or Function.prototype.call of this realm */
static inline BOOL rv_unwrap_kind(JSContext *ctx, JSValueConst f)
{
    JSObject *p;

    if (JS_VALUE_GET_TAG(f) != JS_TAG_OBJECT)
        return FALSE;
    p = JS_VALUE_GET_OBJ(f);
    if (p->class_id == JS_CLASS_BOUND_FUNCTION)
        return p->u.bound_function->argc == 0;
    return p->class_id == JS_CLASS_C_FUNCTION &&
        p->u.cfunc.cproto == JS_CFUNC_generic &&
        p->u.cfunc.c_function.generic == js_function_call &&
        p->u.cfunc.realm == ctx;
}

/* rv_unwrap_kind in RV_CALL_OUT, where is_call already tells whether f is
   Function.prototype.call (its rv_fast): a plain C function, most of
   the calls out of the loop, then pays one test of its class, not the
   tests of rv_unwrap_kind again (about 12 instructions a call, 0.8% of a
   render of tifa's MUI pages, whose calls out are mostly charCodeAt) */
static inline BOOL rv_unwrap_first(JSContext *ctx, JSValueConst f, int is_call)
{
    JSObject *p;

    if (is_call)
        return JS_VALUE_GET_OBJ(f)->u.cfunc.realm == ctx;
    if (JS_VALUE_GET_TAG(f) != JS_TAG_OBJECT)
        return FALSE;
    p = JS_VALUE_GET_OBJ(f);
    return p->class_id == JS_CLASS_BOUND_FUNCTION &&
        p->u.bound_function->argc == 0;
}

/* TRUE when f, what a call that was taken apart now calls, is one the loop
   calls as it would have been called: a function of bytecode of this realm,
   a plain C function, or one to take apart again. A proxy, a function of
   another realm, a C function with data and a value that is not a function
   stay behind the call, which calls or refuses them as before. */
static inline BOOL rv_unwrap_to(JSContext *ctx, JSValueConst f)
{
    JSObject *p;

    if (JS_VALUE_GET_TAG(f) != JS_TAG_OBJECT)
        return FALSE;
    p = JS_VALUE_GET_OBJ(f);
    if (p->class_id == JS_CLASS_BYTECODE_FUNCTION)
        return p->u.func.function_bytecode->realm == ctx;
    return p->class_id == JS_CLASS_C_FUNCTION || rv_unwrap_kind(ctx, f);
}

/* A call of the loop of a bound function with no bound arguments, or of
   Function.prototype.call, made as the call it stands for, in a loop over
   both, with no recursion: the window W (the function, then n arguments)
   and this_v become those of the function they call, the values moved
   with their references. Returns the new n, and the new this in
   rt->rv_unwrap_this, or -1 when there was nothing to take apart. Such a
   call then does not count a level of call depth or poll for the wrappers,
   and leaves no frame of Function.prototype.call ("at call (native)") in a
   stack trace, as in V8. new.target is not involved: NEW does not come
   here. */
static no_inline __exception int rv_unwrap_call(JSContext *ctx, JSValue *W, int n, JSValue this_v)
{
    int done = 0;

    for (;;) {
        JSValue f = W[0], t;
        JSObject *p;

        /* a stop asked while a long chain is taken apart leaves the rest to
           the call out of the loop, which polls and throws it */
        if (!rv_unwrap_kind(ctx, f) || unlikely(poll_flag(&ctx->rt->interrupt_flag)))
            break;
        p = JS_VALUE_GET_OBJ(f);
        if (p->class_id == JS_CLASS_BOUND_FUNCTION) {
            JSBoundFunction *bf = p->u.bound_function;
            if (!rv_unwrap_to(ctx, bf->func_obj))
                break;
            W[0] = JS_DupValue(ctx, bf->func_obj);
            t = this_v;
            this_v = JS_DupValue(ctx, bf->this_val);
            JS_FreeValue(ctx, f);
            JS_FreeValue(ctx, t);
        } else {
            /* f is call: what it calls is the this of the call */
            if (!rv_unwrap_to(ctx, this_v))
                break;
            W[0] = this_v;
            if (n == 0) {
                this_v = JS_UNDEFINED;
            } else {
                this_v = W[1];
                memmove(W + 1, W + 2, sizeof(W[0]) * (n - 1));
                W[n] = JS_UNDEFINED;
                n--;
            }
            JS_FreeValue(ctx, f);
        }
        done = 1;
    }
    if (!done)
        return -1;
    ctx->rt->rv_unwrap_this = this_v;
    return n;
}

/* TRUE when f, what rv_unwrap_call left to call, is a converted function
   (of this realm, as rv_unwrap_to took it): the loop calls it in a frame
   of its own (rv_call_args), as the call of it from the loop would */
static inline BOOL rv_unwrap_in_loop(JSValueConst f)
{
    JSObject *p;

    if (JS_VALUE_GET_TAG(f) != JS_TAG_OBJECT)
        return FALSE;
    p = JS_VALUE_GET_OBJ(f);
    return p->class_id == JS_CLASS_BYTECODE_FUNCTION &&
        p->u.func.function_bytecode->rv->arg_count >= 0;
}
#elif RV_PART == RV_PART_RUN
    /* moves */
 rv_MOV:
    ip = pc; pc += 2;
    RV_R(ip[0]) = JS_DupValue(ctx, RV_R(ip[1]));
    RV_NEXT();
 rv_MOVL:
    ip = pc; pc += 2;
    {
        JSValue v = JS_DupValue(ctx, RV_R(ip[1])), old = RV_R(ip[0]);
        RV_R(ip[0]) = v;
        JS_FreeValue(ctx, old);
    }
    RV_NEXT();
 rv_SETL:
    ip = pc; pc += 2;
    {
        JSValue old = RV_R(ip[0]);
        RV_R(ip[0]) = RV_R(ip[1]);
        JS_FreeValue(ctx, old);
    }
    RV_NEXT();
    /* LOADK and LOADKL: a constant with no reference count */
 rv_LOADK:
    ip = pc; pc += 2;
    RV_R(ip[0]) = RV_K(ip[1]);
    RV_NEXT();
 rv_LOADKL:
    ip = pc; pc += 2;
    {
        JSValue old = RV_R(ip[0]);
        RV_R(ip[0]) = RV_K(ip[1]);
        JS_FreeValue(ctx, old);
    }
    RV_NEXT();
 rv_LOADKR:
    ip = pc; pc += 2;
    RV_R(ip[0]) = JS_DupValue(ctx, RV_K(ip[1]));
    RV_NEXT();
 rv_LOADKRL:
    ip = pc; pc += 2;
    {
        JSValue old = RV_R(ip[0]);
        RV_R(ip[0]) = JS_DupValue(ctx, RV_K(ip[1]));
        JS_FreeValue(ctx, old);
    }
    RV_NEXT();
    /* the shuffles of the stack ops between temps: no reference changes */
 rv_MOVT:
    ip = pc; pc += 2;
    RV_R(ip[0]) = RV_R(ip[1]);
    RV_NEXT();
 rv_SWAP:
    ip = pc; pc += 2;
    {
        JSValue v = RV_R(ip[0]);
        RV_R(ip[0]) = RV_R(ip[1]);
        RV_R(ip[1]) = v;
    }
    RV_NEXT();

    /* add and sub: two ints with an int result here, any other two numbers
       in rv_arith_num and the rest in rv_arith_other, both shared by the
       eight of them, so that the code of each stays as short as the int
       case needs */
#define RV_ARITH(label, cop, bexpr, isloc)                              \
 label:                                                                 \
    ip = pc; pc += 3;                                                   \
    {                                                                   \
        JSValue a = RV_R(ip[1]), bv = (bexpr);                          \
        if (likely(JS_VALUE_IS_BOTH_INT(a, bv)) && !RV_INJ_ARMED) {     \
            int64_t r = (int64_t)JS_VALUE_GET_INT(a) cop JS_VALUE_GET_INT(bv); \
            if (likely((int)r == r)) {                                  \
                if (isloc) {                                            \
                    JSValue old = RV_R(ip[0]);                          \
                    RV_R(ip[0]) = JS_MKVAL(JS_TAG_INT, (int)r);         \
                    JS_FreeValue(ctx, old);                             \
                } else {                                                \
                    RV_R(ip[0]) = JS_MKVAL(JS_TAG_INT, (int)r);         \
                }                                                       \
                RV_NEXT();                                              \
            }                                                           \
        }                                                               \
        if (RV_BOTH_NUMBERS(a, bv) && !RV_INJ_ARMED)                    \
            goto rv_arith_num;                                          \
        goto rv_arith_other;                                            \
    }

    RV_ARITH(rv_ADD, +, RV_R(ip[2]), FALSE)
    RV_ARITH(rv_ADDL, +, RV_R(ip[2]), TRUE)
    RV_ARITH(rv_ADDK, +, RV_K(ip[2]), FALSE)
    RV_ARITH(rv_ADDKL, +, RV_K(ip[2]), TRUE)
    RV_ARITH(rv_SUB, -, RV_R(ip[2]), FALSE)
    RV_ARITH(rv_SUBL, -, RV_R(ip[2]), TRUE)
    RV_ARITH(rv_SUBK, -, RV_K(ip[2]), FALSE)
    RV_ARITH(rv_SUBKL, -, RV_K(ip[2]), TRUE)

    /* add and sub with the constant on the left (1 + x, "<" + x, 31 - x):
       two ints with an int result here, two strings in rv_add_str, the
       rest in rv_binop_slow */
#define RV_KARITH(label, cop, opc)                                      \
 label:                                                                 \
    ip = pc; pc += 3;                                                   \
    {                                                                   \
        JSValue a = RV_K(ip[1]), bv = RV_R(ip[2]);                      \
        if (likely(JS_VALUE_IS_BOTH_INT(a, bv)) && !RV_INJ_ARMED) {     \
            int64_t r = (int64_t)JS_VALUE_GET_INT(a) cop JS_VALUE_GET_INT(bv); \
            if (likely((int)r == r)) {                                  \
                RV_PUTD(ip[0], JS_MKVAL(JS_TAG_INT, (int)r));           \
                RV_NEXT();                                              \
            }                                                           \
        }                                                               \
        RV_SYNC_TOP();                                                  \
        if ((opc) == OP_add && JS_IsString(bv) &&                       \
            (n = rv_add_str(ctx, F, ip, 2)) <= 0) {                     \
            if (n)                                                      \
                goto rv_exception;                                      \
            RV_NEXT();                                                  \
        }                                                               \
        if (rv_binop_slow(ctx, F, ip, opc, 2, TRUE) < 0)                \
            goto rv_exception;                                          \
    }                                                                   \
    RV_NEXT();
    RV_KARITH(rv_KADD, +, OP_add)
    RV_KARITH(rv_KSUB, -, OP_sub)
#undef RV_KARITH

    /* two numbers that are not two ints with an int result, as QuickJS's
       OP_add and OP_sub: a float. Which of the eight it is comes from the
       opcode byte again (arith: 1 a local destination, 2 a constant
       operand, 4 sub), not from a value each handler sets: a value set on
       the way out made LLVM keep it, and pc, in registers through the int
       case of all eight. The handlers test the tags, which they have in
       registers, and the number code is here once: written into each
       handler it moved registers of the whole loop and made the pages run
       more instructions (docs/internals/changes/operators.md). */
 rv_arith_num:
    arith = ip[-1] - RV_ADD;
    {
        double d1 = RV_NUMBER(RV_R(ip[1]));
        double d2 = RV_NUMBER((arith & 2) ? RV_K(ip[2]) : RV_R(ip[2]));
        ret_val = __JS_NewFloat64(ctx, (arith & 4) ? d1 - d2 : d1 + d2);
        if (arith & 1) {
            JSValue old = RV_R(ip[0]);
            RV_R(ip[0]) = ret_val;
            JS_FreeValue(ctx, old);
        } else {
            RV_R(ip[0]) = ret_val;
        }
    }
    RV_NEXT();

    /* the rest of add and sub: two strings in rv_add_str, else
       rv_binop_slow */
 rv_arith_other:
    arith = ip[-1] - RV_ADD;
    {
        JSValue a = RV_R(ip[1]);
        RV_SYNC_TOP();
        if (!(arith & 4) && JS_IsString(a) &&
            (n = rv_add_str(ctx, F, ip, (arith >> 1) & 1)) <= 0) {
            if (n)
                goto rv_exception;
            RV_NEXT();
        }
        if (rv_binop_slow(ctx, F, ip, (arith & 4) ? OP_sub : OP_add, (arith >> 1) & 1, TRUE) < 0)
            goto rv_exception;
    }
    RV_NEXT();

#define RV_JBOOL(label, jt)                                             \
 label:                                                                 \
    ip = pc; pc += 3;                                                   \
    {                                                                   \
        JSValue v = RV_R(ip[0]);                                        \
        int res;                                                        \
        if ((uint32_t)JS_VALUE_GET_TAG(v) <= JS_TAG_UNDEFINED) {        \
            res = JS_VALUE_GET_INT(v) != 0;                             \
        } else if (!RV_TRUTH_OBJ(v, (int8_t)ip[0], res)) {              \
            RV_SYNC_TOP();                                              \
            res = rv_tobool_slow(ctx, F, (int8_t)ip[0]);                \
            RV_JUMP_SLOW(res == (jt), (int16_t)get_u16(ip + 1), 0);     \
        }                                                               \
        RV_JUMP_POLL(res == (jt), 0);                                   \
        if (res == (jt)) {                                              \
            int off = (int16_t)get_u16(ip + 1);                         \
            if (off < 0)                                                \
                RV_BACK(off);                                \
            pc += off;                                                  \
        }                                                               \
    }                                                                   \
    RV_NEXT();

    RV_JBOOL(rv_JF, 0)
    RV_JBOOL(rv_JT, 1)

 rv_GOTO:
    ip = pc; pc += 2;
    {
        int off = (int16_t)get_u16(ip);
        if (RV_INTERRUPTED())
            goto rv_exception;
        if (off < 0)
            RV_BACK(off);
        pc += off;
    }
    RV_NEXT();

    /* get_field: a data property found with nothing run, as the fast
       path of get_field in upstream's interpreter, else rv_getf_slow. GETF
       writes a temp, which holds nothing to free (the pass gives each result
       a temp no entry owns), GETFL a local (rv_store) and GETFT either.
       The site keeps the slot of the own data property it last found
       (ip + 6), and a read first looks at that slot of the shape the
       object has now: the same key there, a data property, is what
       find_own_property would find, since a shape has a key once. So the
       slot needs no invalidation, holds no reference, and is right for any
       object of any shape and realm: a hit costs about as many
       instructions as the lookup, but the address of the value waits on
       the object and the slot only, not on the shape and its hash. The
       stack of an error is never kept (its value can be the marker of a
       stack not formatted yet).
       A key found on the prototype of the object is kept with the id of
       the shape of the object (rv_getf_keep): the same id, which a shape
       has only while it is in the shape hash table, means the same
       prototype, keys and flags, so the object has no such key of its own
       and the slot is checked in the shape its prototype has now. Of the
       exotic objects only an array or arguments object with fast elements,
       read by a key that is not an index, takes that slot (a method of
       Array.prototype before a call). */
#define RV_GETFIELD(label, temp, tdst)                                  \
 label:                                                                 \
    ip = pc; pc += 14;                                                  \
    {                                                                   \
        JSValue obj = RV_R(ip[1]), val;                                 \
        JSAtom atom = get_u32(ip + 2);                                  \
        JSProperty *pr;                                                 \
        JSShapeProperty *prs;                                           \
        if (likely(JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT))             \
            p = JS_VALUE_GET_OBJ(obj);                                  \
        else                                                            \
            p = goasm_field_proto(ctx, obj, atom);                      \
        if (likely(p) && !RV_INJ_ARMED) {                               \
            uint32_t i_ = get_u32(ip + 6), id_ = get_u32(ip + 10);      \
            JSShape *sh_ = p->shape;                                    \
            JSObject *p0_ = p, *h_ = p;                                 \
            if (id_ != 0) {                                             \
                if (sh_->id != id_ ||                                   \
                    (p->is_exotic && !goasm_field_goes_on(p, atom)) ||  \
                    ctx->rv_renumbered)                                 \
                    goto label ## _look;                                \
                h_ = sh_->proto;                                        \
                sh_ = h_->shape;                                        \
            }                                                           \
            if (likely(i_ < (uint32_t)sh_->prop_count)) {               \
                JSShapeProperty *q_ = get_shape_prop(sh_) + i_;         \
                if (likely(q_->atom == atom &&                          \
                           !(q_->flags & JS_PROP_TMASK))) {             \
                    val = JS_DupValue(ctx, h_->prop[i_].u.value);       \
                    goto label ## _got;                                 \
                }                                                       \
            }                                                           \
        label ## _look:                                                 \
            for(;;) {                                                   \
                prs = find_own_property(&pr, p, atom);                  \
                if (prs) {                                              \
                    if (unlikely(prs->flags & JS_PROP_TMASK))           \
                        goto label ## _slow;                            \
                    if (atom == JS_ATOM_stack &&                        \
                        JS_VALUE_GET_TAG(pr->u.value) == JS_TAG_OBJECT) \
                        goto label ## _slow;                            \
                    val = JS_DupValue(ctx, pr->u.value);                \
                    if (atom != JS_ATOM_stack)                          \
                        rv_getf_keep(ctx, ip, p0_, p, prs);             \
                    break;                                              \
                }                                                       \
                if (unlikely(p->is_exotic) &&                           \
                    !goasm_field_goes_on(p, atom))                      \
                    goto label ## _slow;                                \
                p = p->shape->proto;                                    \
                if (!p) {                                               \
                    val = JS_UNDEFINED;                                 \
                    break;                                              \
                }                                                       \
            }                                                           \
        label ## _got:                                                  \
            if (tdst)                                                   \
                RV_R(ip[0]) = val;                                      \
            else                                                        \
                RV_PUTD(ip[0], val);                                    \
            if (temp)                                                   \
                JS_FreeValue(ctx, obj);                                 \
            RV_NEXT();                                                  \
        }                                                               \
        /* the length of a string, which has no shape to look in */     \
        if (atom == JS_ATOM_length && !RV_INJ_ARMED) {                  \
            int n_ = rv_str_length(obj);                                \
            if (n_ >= 0) {                                              \
                RV_PUTD(ip[0], JS_NewInt32(ctx, n_));                   \
                if (temp)                                               \
                    JS_FreeValue(ctx, obj);                             \
                RV_NEXT();                                              \
            }                                                           \
        }                                                               \
    label ## _slow:                                                     \
        RV_SYNC_TOP();                                                  \
        if (rv_getf_slow(ctx, F, ip, temp))                             \
            goto rv_exception;                                          \
    }                                                                   \
    RV_NEXT();

    RV_GETFIELD(rv_GETF, FALSE, TRUE)
    RV_GETFIELD(rv_GETFL, FALSE, FALSE)
    RV_GETFIELD(rv_GETFT, TRUE, FALSE)

    /* put_field. The site keeps two things.
       The slot of the own writable data property it last set (ip + 7): a
       store first looks at that slot of the shape the object has now, as a
       read of a name does (RV_GETFIELD). The same key there with these flags
       is what find_own_property finds, since a shape has a key once, so the
       slot needs no invalidation and holds no reference.
       The step it last made for an object without the key (ip + 11, see
       js_shape_step_end): the id of the shape the object had, the shape
       add_property gave it, the id of that shape and the epoch of the
       runtime. An object of the same id has the same prototype, keys and
       flags, so it has no such key and the same way of prototypes, and while
       the epoch is the same nothing on that way changed and the shape kept
       is alive; with its id unchanged it still has those keys and flags. An
       ordinary extensible object then takes it as add_property takes a shape
       it finds, without the walk up its prototypes (rv_put_atom_new) or the
       lookup in the shape hash table. The step holds no reference, so a
       site keeps no shape and no prototype alive. */
 rv_PUTF:
    /* a literal step, as TestRegvmJumpsCount reads the moves of pc */
    ip = pc; pc += 31;
    {
        _Static_assert(RV_PUTF_LEN == 31, "the step of PUTF is RV_PUTF_LEN");
        int flags = ip[2];
        JSValue obj = RV_R(ip[0]);
        JSProperty *pr;
        JSShapeProperty *prs;
        if (likely(JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT) && !RV_INJ_ARMED) {
            JSAtom atom = get_u32(ip + 3);
            uint32_t i_ = get_u32(ip + 7);
            JSShape *sh_;
            JSValue val;
            p = JS_VALUE_GET_OBJ(obj);
            sh_ = p->shape;
            if (likely(i_ < (uint32_t)sh_->prop_count)) {
                prs = get_shape_prop(sh_) + i_;
                if (likely(prs->atom == atom &&
                           (prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE |
                                          JS_PROP_LENGTH)) == JS_PROP_WRITABLE)) {
                    pr = &p->prop[i_];
                    goto rv_PUTF_set;
                }
            }
            if (sh_->id == get_u32(ip + 11) &&
                get_u32(ip + 19) == ctx->rt->shape_step_epoch) {
                JSShape *sh1_ = (JSShape *)(uintptr_t)get_u64(ip + 23);
                if (likely(sh1_->id == get_u32(ip + 15) && p->extensible &&
                           !p->is_exotic && p->class_id != JS_CLASS_GLOBAL_OBJECT)) {
                    int r;
                    if (likely(sh1_->prop_size == sh_->prop_size &&
                               !js_props_inline(p))) {
                        js_shape_found(ctx);
                        p->shape = js_dup_shape(sh1_);
                        js_shape_release(ctx, sh1_, sh_);
                        pr = &p->prop[sh1_->prop_count - 1];
                        if (flags & RV_PUT_VAL_K)
                            pr->u.value = JS_DupValue(ctx, RV_K(ip[1]));
                        else if (flags & RV_PUT_VAL_TEMP)
                            pr->u.value = RV_R(ip[1]);
                        else
                            pr->u.value = JS_DupValue(ctx, RV_R(ip[1]));
                        if (flags & RV_PUT_OBJ_TEMP)
                            JS_FreeValue(ctx, obj);
                        RV_NEXT();
                    }
                    RV_SYNC_TOP();
                    r = rv_putf_step(ctx, F, ip, p, sh1_);
                    if (r < 0)
                        goto rv_exception;
                    RV_NEXT();
                }
            }
            prs = find_own_property(&pr, p, atom);
            if (prs && likely((prs->flags & (JS_PROP_TMASK | JS_PROP_WRITABLE |
                                             JS_PROP_LENGTH)) == JS_PROP_WRITABLE)) {
                put_u32((uint8_t *)ip + 7, prs - get_shape_prop(p->shape));
            rv_PUTF_set:
                if (flags & RV_PUT_VAL_K)
                    val = JS_DupValue(ctx, RV_K(ip[1]));
                else if (flags & RV_PUT_VAL_TEMP)
                    val = RV_R(ip[1]);
                else
                    val = JS_DupValue(ctx, RV_R(ip[1]));
                js_const_value(ctx, p, pr);
                set_value(ctx, &pr->u.value, val);
                if (flags & RV_PUT_OBJ_TEMP)
                    JS_FreeValue(ctx, obj);
                RV_NEXT();
            }
            if (!prs) {
                int r;
                RV_SYNC_TOP();
                r = rv_putf_atom(ctx, F, ip, p);
                if (r > 0)
                    RV_NEXT();
                if (r < 0)
                    goto rv_exception;
            }
        }
        RV_SYNC_TOP();
        if (rv_putf_slow(ctx, F, ip))
            goto rv_exception;
    }
    RV_NEXT();

    /* GETVR writes a temp, which holds nothing to free, GETVRL a local */
 rv_GETVR:
    ip = pc; pc += 3;
    RV_R(ip[0]) = JS_DupValue(ctx, *RV_VREF(F, get_u16(ip + 1))->pvalue);
    RV_NEXT();
 rv_GETVRL:
    ip = pc; pc += 3;
    RV_PUTD(ip[0], JS_DupValue(ctx, *RV_VREF(F, get_u16(ip + 1))->pvalue));
    RV_NEXT();

 rv_FREE:
    ip = pc; pc += 1;
    JS_FreeValue(ctx, RV_R(ip[0]));
    RV_NEXT();

 rv_POLL:
    poll_count(POLL_WEIGHT);
    if (RV_INTERRUPTED())
        goto rv_exception;
    RV_NEXT();

    /* call: w argc, func and the arguments at w, where the old stack has
       them. this is undefined (CALL), the temp at w - 1, moved (CALLM), or
       the local t of CALLML t w argc, copied with a reference. The result
       goes to the first slot of the call: w, or w - 1 with a this. A
       converted function of the same realm with no more arguments than
       parameters gets its frame from w, anything else is called as QuickJS's
       interpreter calls it.

       The poll comes first, while only F and pc are live: values live
       across its call to the host would be kept on the stack, on the way
       of every call. A call out of the loop counts it again in
       JS_CallInternal, which only polls sooner. The first call of a
       function not yet converted converts it and runs the instruction
       again (CALLS goes on after its copies). */
#define RV_CALLOP(label, len, dstexpr, thisexpr, args, seg, out)             \
 label:                                                                 \
    poll_count(POLL_WEIGHT);                                            \
    ip = pc + (len) - 2;                                                \
    pc += (len);                                                        \
    RV_CALL_BODY(label, dstexpr, args, seg, out,                        \
                 pc -= (len) + 1; RV_NEXT(), thisexpr)
/* thisexpr last, as JS_UNDEFINED has commas */
#define RV_CALL_BODY(label, dstexpr, args, seg, out, again, ...)        \
    {                                                                   \
        int argc1 = ip[1];                                              \
        JSValue fv, *Wc = F + (int8_t)ip[0];                            \
        dst = (dstexpr);                                                \
        fv = Wc[0];                                                     \
        /* the throw-injection test makes the call out, where it fails */ \
        if (likely(JS_VALUE_GET_TAG(fv) == JS_TAG_OBJECT) && !RV_INJ_ARMED) { \
            JSFunctionBytecode *cb;                                     \
            RVFunc *crf;                                                \
            JSValue *Fn;                                                \
            p = JS_VALUE_GET_OBJ(fv);                                   \
            if (unlikely(p->class_id != JS_CLASS_BYTECODE_FUNCTION))    \
                goto label ## _out;                                     \
            /* the record kept in the function object: the bytecode    \
               is not read on the way in */                             \
            crf = js_func_rv(p);                                        \
        label ## _rf:                                                   \
            /* not converted yet, refused, more arguments than          \
               parameters, or a function that reads its arguments */    \
            if (unlikely(argc1 > crf->argmax)) {                        \
                if (crf->arg_count >= 0) {                              \
                    this_v = (__VA_ARGS__);                             \
                    W = Wc;                                             \
                    n = argc1;                                          \
                    goto args;                                          \
                }                                                       \
                if (crf != RV_UNCONVERTED)                              \
                    goto label ## _out;                                 \
                cb = p->u.func.function_bytecode;                       \
                if (cb->rv != RV_UNCONVERTED) {                         \
                    /* converted (or refused) after p was made */       \
                    crf = js_func_rv(p) = cb->rv;                       \
                    goto label ## _rf;                                  \
                }                                                       \
                RV_SYNC_TOP();                                          \
                /* left unconverted: out of memory, thrown by the  */   \
                /* call out (JS_CallInternal) */                        \
                if (rv_convert(ctx, cb) == RV_UNCONVERTED)              \
                    goto label ## _out;                                 \
                js_func_rv(p) = cb->rv;                                 \
                again;                                                  \
            }                                                           \
            if (unlikely(crf->realm != ctx))                            \
                goto label ## _out;                                     \
            Fn = (JSValue *)((uint8_t *)Wc + crf->fofs_b);              \
            if (unlikely((uint8_t *)Wc + crf->room_b >                  \
                         (uint8_t *)rt->rv_end))                        \
                goto label ## _seg;                                     \
            /* the checks of the entry of JS_CallInternal */            \
            if (unlikely(poll_flag(&rt->interrupt_flag)) ||             \
                unlikely(js_uncatchable_pending(rt)) ||                 \
                unlikely(rt->call_depth >= rt->max_call_depth))         \
                goto label ## _out;                                     \
            rt->call_depth++;                                           \
            if (unlikely(argc1 != crf->arg_count))                      \
                rv_undefined(Wc + 1 + argc1, crf->arg_count - argc1);   \
            *(JSValue *)((uint8_t *)Wc + crf->this_b) = (__VA_ARGS__);  \
            if (crf->var_count)                                         \
                rv_undefined(Fn - crf->var_count, crf->var_count);      \
            h = (RVHeader *)Fn;                                         \
            h->caller = F;                                              \
            h->retpc = pc;                                              \
            h->rf = crf;                                                \
            RV_COUNT_RUN(crf);                                          \
            RV_PEAK(rt, Fn + crf->fsize);                              \
            h->k = crf->k;                                              \
            h->dst = (uint16_t)dst;                                     \
            h->var_refs = p->u.func.var_refs;                           \
            F = Fn;                                                     \
            pc = crf->code;                                             \
            RV_TICK();                                                  \
            RV_NEXT();                                                  \
        }                                                               \
    label ## _out:                                                      \
        this_v = (__VA_ARGS__);                                         \
        W = Wc;                                                         \
        n = argc1;                                                      \
        goto out;                                                       \
    label ## _seg:                                                      \
        this_v = (__VA_ARGS__);                                         \
        W = Wc;                                                         \
        n = argc1;                                                      \
        goto seg;                                                       \
    }

    RV_CALLOP(rv_CALL, 2, (int8_t)ip[0], JS_UNDEFINED, rv_call_args, rv_call_seg, rv_call_out)
    RV_CALLOP(rv_CALLM, 2, (int8_t)ip[0] - 1, F[dst], rv_call_args, rv_call_seg, rv_call_out)
    RV_CALLOP(rv_CALLML, 3, (int8_t)ip[0] - 1, JS_DupValue(ctx, RV_R(ip[-1])),
              rv_call_args, rv_call_seg, rv_call_out)
    /* the same, the result dropped: a frame of the loop gets RV_DST_DROP,
       which its return frees, a call out of the loop frees it here */
    RV_CALLOP(rv_CALLD, 2, RV_DST_DROP, JS_UNDEFINED, rv_call_args_d, rv_call_seg_d, rv_call_out_d)
    RV_CALLOP(rv_CALLMD, 2, RV_DST_DROP, F[(int8_t)ip[0] - 1], rv_call_args_d, rv_call_seg_d, rv_call_out_d)
    RV_CALLOP(rv_CALLMLD, 3, RV_DST_DROP, JS_DupValue(ctx, RV_R(ip[-1])),
              rv_call_args_d, rv_call_seg_d, rv_call_out_d)

    /* CALLS w argc k s1 .. sk: CALL, the last k arguments copied into the
       window first (rv_call_copy), before any check that can leave the
       instruction, so that every way out finds the window full and the
       call's own, as after the MOVs it stands for. The first call of a
       function not yet converted goes on after the copies. */
#define RV_CALLSOP(label, dstexpr, args, seg, out)                      \
 label:                                                                 \
    poll_count(POLL_WEIGHT);                                            \
    ip = pc;                                                            \
    pc += 3 + ip[2];                                                    \
    rv_call_copy(ctx, F, ip);                                           \
 label ## _go:                                                          \
    RV_CALL_BODY(label, dstexpr, args, seg, out, goto label ## _go,     \
                 JS_UNDEFINED)

    RV_CALLSOP(rv_CALLS, (int8_t)ip[0], rv_call_args, rv_call_seg, rv_call_out)
    RV_CALLSOP(rv_CALLSD, RV_DST_DROP, rv_call_args_d, rv_call_seg_d, rv_call_out_d)
#undef RV_CALLOP
#undef RV_CALLSOP
#undef RV_CALL_BODY

    /* a converted function called with more arguments than parameters,
       or one that reads its arguments: the checks of the fast entry, then
       its frame from rv_enter_args, which moves the declared arguments up
       past the extra ones (their room counted) and stores argc. Only F and
       pc are live after it. */
#define RV_CALL_ARGS(label, seg, out)                                   \
 label:                                                                 \
    p = JS_VALUE_GET_OBJ(W[0]);                                         \
    rf = p->u.func.function_bytecode->rv;                               \
    if (unlikely(p->u.func.function_bytecode->realm != ctx))            \
        goto out;                                                       \
    if (unlikely((uint8_t *)(W + (n > rf->arg_count ? n + 1 : 0)) + rf->room_b > \
                 (uint8_t *)rt->rv_end))                                \
        goto seg;                                                       \
    if (unlikely(poll_flag(&rt->interrupt_flag)) ||                     \
        unlikely(js_uncatchable_pending(rt)) ||                         \
        unlikely(rt->call_depth >= rt->max_call_depth))                 \
        goto out;                                                       \
    rt->call_depth++;                                                   \
    F = rv_enter_args(ctx, F, pc, W, n, this_v, dst);                   \
    pc = ((RVHeader *)F)->rf->code;                                     \
    RV_NEXT();

    /* the frame of a converted callee of the same realm does not fit in
       the segment of the register stack in use: the window moved to the
       next segment, made large enough for it, and the frame made there by
       the slow entry, flagged so that its return steps back
       (engine/regvm-entry.h). The checks of the fast entry first. */
#define RV_CALL_SEG(label, out)                                         \
 label:                                                                 \
    rf = JS_VALUE_GET_OBJ(W[0])->u.func.function_bytecode->rv;          \
    if (unlikely(poll_flag(&rt->interrupt_flag)) ||                     \
        unlikely(js_uncatchable_pending(rt)) ||                         \
        unlikely(rt->call_depth >= rt->max_call_depth))                 \
        goto out;                                                       \
    W = rv_seg_move(ctx, F, W, n, this_v, rf);                          \
    if (unlikely(!W))                                                   \
        goto rv_exception;                                              \
    rt->call_depth++;                                                   \
    F = rv_enter_args(ctx, F, pc, W, n, this_v, dst);                   \
    ((RVHeader *)F)->dst |= RV_DST_SEG;                                 \
    pc = rf->code;                                                      \
    RV_NEXT();

    /* a call out of the loop: JS_CallInternal throws what the entry
       refused. The result goes to the slot dst, or is freed (store). */
#define RV_CALL_OUT(label, store, args, fast_fns)                       \
 label:                                                                 \
    RV_COUNT(rt, JS_VALUE_GET_TAG(W[0]) == JS_TAG_OBJECT &&             \
             JS_VALUE_GET_OBJ(W[0])->class_id == JS_CLASS_BYTECODE_FUNCTION ? 2 : 3); \
    rt->rv_top = W + 1 + n;                                             \
    sf->cur_pc = pc;                                                    \
    sf->cur_sp = F;                                                     \
    if (unlikely((i = JS_VALUE_GET_TAG(W[0]) == JS_TAG_OBJECT ?         \
                      JS_VALUE_GET_OBJ(W[0])->rv_fast : RV_FAST_NONE) !=  \
                 RV_FAST_NONE) && !RV_INJ_ARMED &&                       \
        !JS_IsUninitialized(ret_val = fast_fns[i](ctx, W, n, this_v))) \
        ; /* answered without the call: hasOwnProperty.call(o, k), as   \
             QuickJS's OP_call_method, and the built-ins of             \
             rv_fast_kind (rv_fast_call, rv_fast_builtin).              \
             One call site for both keeps the loop's registers as they  \
             were (a second one spilled on arm64). i keeps the kind     \
             for rv_unwrap_first */                                     \
    else if (RV_INJ_HIT(ctx))                                           \
        ret_val = JS_EXCEPTION;                                         \
    else if (unlikely(rv_unwrap_first(ctx, W[0], i == RV_FAST_CALL)) && \
             !RV_INJ_ARMED &&                                           \
             (i = rv_unwrap_call(ctx, W, n, this_v)) >= 0 &&            \
             (n = i, this_v = rt->rv_unwrap_this,                       \
              rv_unwrap_in_loop(W[0])))                                 \
        goto args; /* bound or call taken apart: a call in the loop */  \
    else if (js_call_c_direct_ok(rt, W[0]))                             \
        ret_val = js_call_c_direct(ctx, W[0], this_v, n, W + 1);        \
    else if (rv_entry_fast(rt, W[0]))                                   \
        /* register code called with more arguments than it has, or     \
           from another realm: a run of its own, as QuickJS's           \
           interpreter calls it */                                      \
        ret_val = JS_RegvmRun(ctx, W[0], this_v, JS_UNDEFINED, n, W + 1); \
    else                                                                \
        ret_val = JS_CallInternal(ctx, W[0], this_v, JS_UNDEFINED, n, W + 1, 0); \
    for (i = 0; i <= n; i++)                                            \
        JS_FreeValue(ctx, W[i]);                                        \
    JS_FreeValue(ctx, this_v);                                          \
    if (unlikely(JS_IsException(ret_val)))                              \
        goto rv_exception;                                              \
    store;                                                              \
    RV_NEXT();

    RV_CALL_ARGS(rv_call_args, rv_call_seg, rv_call_out)
    RV_CALL_ARGS(rv_call_args_d, rv_call_seg_d, rv_call_out_d)
    RV_CALL_SEG(rv_call_seg, rv_call_out)
    RV_CALL_SEG(rv_call_seg_d, rv_call_out_d)
    RV_CALL_OUT(rv_call_out, F[dst] = ret_val, rv_call_args, rv_fast_fns)
    RV_CALL_OUT(rv_call_out_d, JS_FreeValue(ctx, ret_val), rv_call_args_d, rv_fast_drop_fns)
#undef RV_CALL_ARGS
#undef RV_CALL_SEG
#undef RV_CALL_OUT

#endif

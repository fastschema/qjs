/*
 * Copyright (c) 2026 The liustack/beastjs Authors.
 * SPDX-License-Identifier: MIT
 * Use of this source code is governed by the MIT license in LICENSE at the
 * root of this repository.
 */

/* The arguments of a frame in the register loop: the arguments object
   (special_object ARGUMENTS and MAPPED_ARGUMENTS, whose pass case is in
   regvm-ops-ctor.h with the other special objects) and rest. Read once for
   each part, see regvm-areas.h.

   A function whose code reads its arguments has rf->args set and
   rf->argmax -1, so that every call of it takes the slow entry of the call
   op (rv_enter_args), which stores the real count in the header. A frame
   called with more arguments than arg_count keeps the extra ones right
   below its func slot (regvm.h): argument i is F[-fofs + 1 + i] below
   arg_count, the extra ones follow from F[-fofs - (argc - arg_count)]. */

#if RV_PART == RV_PART_LIST
RV_OP(ARGS)     /* d kind first16: d = the arguments object (kind 0), the
                   mapped one (1), or the array of the arguments from first
                   (2, rest) */
RV_OP(ARGLEN)   /* d a: arguments.length, a the arguments local of
                   rv_lazy_args */
RV_OP(ARGGET)   /* d a key: arguments[key], the same a */
RV_OP(ARGMAT)   /* d a: d = the object in a, built there first if a is
                   undefined: any other read of the same a */
RV_OP(CALLMA)   /* w a drop: f.apply(t, arguments), the window w as the
                   CALLM (drop: CALLMD) right after it has it, but for its
                   last argument, a the arguments local of rv_lazy_args */
RV_OP(CALLR)    /* qjs: w n kind: f(a, b, ...r), o.f(...r) or new C(...r),
                   the kind RV_CALLR_, where r is the local of
                   rv_lazy_args: the window w of a CALL, a CALLM or a NEW
                   with the n arguments before the spread. It goes on after
                   the code below it, which makes the array of the arguments
                   and does the same, when it could make the call itself */
RV_OP(CALLV)    /* qjs: w n kind: as CALLR for a spread of any value, which is
                   the temp after the n arguments */
#elif RV_PART == RV_PART_INFO
    case OP_rest:
        return 0;
#elif RV_PART == RV_PART_PASS_FN
#define RV_ARGS_PLAIN 0
#define RV_ARGS_MAPPED 1
#define RV_ARGS_REST 2

/* ARGS d kind first into the temp of the top of the stack. The function
   then reads its arguments: rf->args. */
static void rv_args_pass(RVPass *s, int kind, int first)
{
    int d = rv_tslot(s, s->sp);
    /* the mapped arguments are var refs into the frame's closure state:
       the compiler marks every argument of the function captured, so a
       function with arguments has one */
    if (kind == RV_ARGS_MAPPED && s->b->arg_count && !s->b->var_ref_count) {
        rv_crafted(s);
        return;
    }
    if (kind != RV_ARGS_REST && s->lazy_args && !s->lazy_rest) {
        /* nothing at entry: the put_loc of the local after it is read with
           it, and the local stays undefined until ARGGET builds the
           object (rv_lazy_args) */
        s->skip_to = s->pos + 2 + short_opcode_info(s->bc[s->pos + 2]).size;
        s->args = TRUE;
        return;
    }
    rv_emit(s, RV_ARGS);
    rv_byte(s, d);
    rv_byte(s, kind);
    rv_u16(s, first);
    rv_throws(s, rv_owned(s, 0));
    rv_push(s, RV_E_TEMP, d, 0);
    rv_mark_dst(s, d);
    s->args = TRUE;
}

/* the local an old instruction names, -1 none, -2 an instruction with a
   local this file does not know. *get: it only pushes the value. */
static int rv_named_local(const uint8_t *p, int op, BOOL *get)
{
    *get = FALSE;
    switch (op) {
    case OP_get_loc:
        *get = TRUE;
        /* fall through */
    case OP_put_loc: case OP_set_loc: case OP_set_loc_uninitialized:
    case OP_get_loc_check: case OP_put_loc_check: case OP_set_loc_check:
    case OP_put_loc_check_init: case OP_get_loc_checkthis: case OP_close_loc:
        return get_u16(p + 1);
    case OP_get_loc8:
        *get = TRUE;
        /* fall through */
    case OP_put_loc8: case OP_set_loc8: case OP_inc_loc: case OP_dec_loc:
    case OP_add_loc: case OP_get_loc8_get_field:
        return p[1];
    case OP_get_loc0: case OP_get_loc1: case OP_get_loc2: case OP_get_loc3:
        *get = TRUE;
        return op - OP_get_loc0;
    case OP_put_loc0: case OP_put_loc1: case OP_put_loc2: case OP_put_loc3:
        return op - OP_put_loc0;
    case OP_set_loc0: case OP_set_loc1: case OP_set_loc2: case OP_set_loc3:
        return op - OP_set_loc0;
    case OP_get_loc0_get_field:
        return 0;
    case OP_make_loc_ref:
        return get_u16(p + 5);
    default:
        switch (short_opcode_info(op).fmt) {
        case OP_FMT_loc: case OP_FMT_loc8: case OP_FMT_none_loc:
            return -2;
        }
        return -1;
    }
}

/* as rv_named_local, for the arguments */
static int rv_named_arg(const uint8_t *p, int op, BOOL *get)
{
    *get = FALSE;
    switch (op) {
    case OP_get_arg:
        *get = TRUE;
        /* fall through */
    case OP_put_arg: case OP_set_arg:
        return get_u16(p + 1);
    case OP_get_arg0: case OP_get_arg1: case OP_get_arg2: case OP_get_arg3:
        *get = TRUE;
        return op - OP_get_arg0;
    case OP_put_arg0: case OP_put_arg1: case OP_put_arg2: case OP_put_arg3:
        return op - OP_put_arg0;
    case OP_set_arg0: case OP_set_arg1: case OP_set_arg2: case OP_set_arg3:
        return op - OP_set_arg0;
    case OP_get_arg0_get_field: case OP_get_arg1_get_field:
        *get = TRUE;
        return op - OP_get_arg0_get_field;
    default:
        switch (short_opcode_info(op).fmt) {
        case OP_FMT_arg: case OP_FMT_none_arg:
            return -2;
        }
        return -1;
    }
}

/* the kinds of CALLR */
#define RV_CALLR_PLAIN 0
#define RV_CALLR_METHOD 1
#define RV_CALLR_NEW 2

/* A call whose last argument is a spread of the arguments local or the rest
   parameter of rv_lazy_args, slot from, and the only one, from the array_from
   at pos on, with no jump into it: the offset after its apply, or 0. *n: the
   arguments before it. */
static int rv_callr_at(RVPass *s, int pos, int from, int *n, int *kind)
{
    const uint8_t *bc = s->bc;
    int q = pos, i, k, op, at[8];
    BOOL get;

    for (i = 0; i < 8; i++) {
        if (q >= s->len || s->depth[q] < 0 || (i && s->leader[q]))
            return 0;
        at[i] = q;
        if (bc[q] == OP_apply)
            break;
        q += short_opcode_info(bc[q]).size;
    }
    if (i < 5 || i > 7)
        return 0;
    q += short_opcode_info(OP_apply).size;
    if (q >= s->len || bc[pos] != OP_array_from)
        return 0;
    *n = get_u16(bc + pos + 1);
    op = bc[at[1]];
    k = op >= OP_push_0 && op <= OP_push_7 ? op - OP_push_0 : op == OP_push_i8 ? (int8_t)bc[at[1] + 1] : -1;
    if (k != *n)
        return 0;
    op = bc[at[2]];
    if (short_opcode_info(op).n_push != 1 || short_opcode_info(op).n_pop != 0)
        return 0;
    k = rv_named_arg(bc + at[2], op, &get);
    if (k >= 0) {
        k = rv_arg(s, k);
    } else {
        k = rv_named_local(bc + at[2], op, &get);
        if (k < 0)
            return 0;
        k = rv_loc(s, k);
    }
    if (!get || k != from || bc[at[3]] != OP_append || bc[at[4]] != OP_drop)
        return 0;
    k = get_u16(bc + at[i] + 1);
    if (i == 5 && k == 1)
        *kind = RV_CALLR_NEW; /* super(...r) */
    else if (i == 6 && bc[at[5]] == OP_perm3)
        *kind = k ? RV_CALLR_NEW : RV_CALLR_METHOD;
    else if (i == 7 && bc[at[5]] == OP_undefined && bc[at[6]] == OP_swap && !k)
        *kind = RV_CALLR_PLAIN;
    else
        return 0;
    return q;
}

/* whether the arguments local or the rest parameter, slot from, is spread as
   the last argument of a call. What follows such a call gets a label, where
   CALLR goes. */
static BOOL rv_has_callr(RVPass *s, int from)
{
    int pos, q, n, kind;
    BOOL has = FALSE;
    for (pos = 0; pos < s->len; pos += short_opcode_info(s->bc[pos]).size) {
        if (s->bc[pos] == OP_array_from && (q = rv_callr_at(s, pos, from, &n, &kind)) != 0) {
            s->leader[q] |= RV_LEAD_JUMP;
            has = TRUE;
        }
    }
    return has;
}

/* the get of a local at pos goes straight to the object operand of a
   get_length or a get_array_el, or to the last argument of a call_method
   of two (f.apply(t, arguments), CALLMA), with no jump and no block start
   on the way, so that the entry is still the lazy read of the local there:
   the first instruction after it that pops it, through the depths of
   rv_depths. qjs: a rest whose value a set_arg leaves on the stack is such
   a get too. */
static BOOL rv_lazy_fast(RVPass *s, int pos)
{
    const uint8_t *bc = s->bc;
    int d = s->depth[pos], q, npop, npush, term, target;

    if (d < 0)
        return FALSE; /* not reached: nothing is emitted for it */
    q = pos + short_opcode_info(bc[pos]).size;
    if (bc[pos] == OP_rest)
        q += short_opcode_info(bc[q]).size;
    for (;; q += short_opcode_info(bc[q]).size) {
        if (q >= s->len || s->leader[q] || s->depth[q] < 0)
            return FALSE;
        if (rv_old_info(bc, q, &npop, &npush, &term, &target) < 0)
            return FALSE;
        if (s->depth[q] - npop <= d)
            break;
        if (term || target >= 0)
            return FALSE;
    }
    return (bc[q] == OP_get_length && s->depth[q] == d + 1) ||
           (bc[q] == OP_get_array_el && s->depth[q] == d + 2) ||
           ((bc[q] == OP_call_method || bc[q] == OP_tail_call_method) &&
            get_u16(bc + q + 1) == 2 && s->depth[q] == d + 1);
}

/* the arguments object of b is mapped: a sloppy function with a simple
   parameter list, as the compiler decides it (special_object
   MAPPED_ARGUMENTS) */
static inline BOOL rv_args_mapped(const JSFunctionBytecode *b)
{
    return !(b->js_mode & JS_MODE_STRICT) && b->has_simple_parameter_list;
}

/* The arguments object made only when a read needs it: the slot of its
   local, or 0 when the function makes it at entry. A normal function (no
   generator, no async function) qualifies when the object built later
   holds what the one made at entry would hold then. Strict code
   (special_object ARGUMENTS) copies the values of entry, so no
   instruction may write an argument and no closure capture one. A sloppy
   function with a simple parameter list (MAPPED_ARGUMENTS, rv_args_mapped)
   maps each argument below arg_count to its parameter, whose slot in the
   frame holds its value now whoever wrote it (a closure too, as its var
   ref is that slot while the frame runs), and the arguments past arg_count
   have no name, so nothing writes them: its parameters may be written and
   are captured anyway, only make_arg_ref, a reference of with or eval, is
   refused. In both no closure captures the local (a direct eval or an
   arrow function that reads arguments does), and every read of the local,
   but the put_loc of the prologue (special_object then put_loc), is a get,
   at least one going straight to the object operand of a get_length or a
   get_array_el, or as the second argument of a call_method of two
   (rv_lazy_fast): ARGLEN, ARGGET and CALLMA read the frame there while the
   local is undefined. Any other get, an escape, is ARGMAT, which builds the
   object into the local if it is not there and copies it: from then on
   every read of the call sees that object, as it would the one made at
   entry. Error.stack and the backtrace show no argument, and
   Function.prototype.arguments throws. Not for a function that folds or
   names slots past -128 (the pass reads those differently). One walk for
   the prologue and the writes, one for the reads. 0 too when the pass is
   stopped (rv_pass_stop), which rv_build then looks at. */
static int rv_lazy_args(RVPass *s)
{
    JSFunctionBytecode *b = s->b;
    const uint8_t *bc = s->bc;
    int pos, op, size, a = -1, init = -1, idx, i;
    BOOL get, fast = FALSE, mapped = rv_args_mapped(b);

    if (b->func_kind != JS_FUNC_NORMAL || s->fold || s->wide)
        return 0;
    for (pos = 0; pos < s->len; pos += size) {
        if (rv_pass_stop(s))
            return 0;
        op = bc[pos];
        size = short_opcode_info(op).size;
        switch (op) {
        case OP_special_object:
            if (bc[pos + 1] != OP_SPECIAL_OBJECT_ARGUMENTS &&
                bc[pos + 1] != OP_SPECIAL_OBJECT_MAPPED_ARGUMENTS)
                break;
            /* plain arguments of sloppy code (a parameter list that is not
               simple) are left as they are made: its parameters may be
               written */
            if ((bc[pos + 1] == OP_SPECIAL_OBJECT_MAPPED_ARGUMENTS) != mapped ||
                (!mapped && !(b->js_mode & JS_MODE_STRICT)))
                return 0;
            if (a >= 0 || pos + 2 >= s->len)
                return 0;
            switch (bc[pos + 2]) {
            case OP_put_loc: case OP_put_loc8:
            case OP_put_loc0: case OP_put_loc1: case OP_put_loc2: case OP_put_loc3:
                break;
            default:
                return 0;
            }
            a = rv_named_local(bc + pos + 2, bc[pos + 2], &get);
            init = pos + 2;
            break;
        case OP_make_arg_ref:
            return 0;
        case OP_put_arg: case OP_set_arg:
        case OP_put_arg0: case OP_put_arg1: case OP_put_arg2: case OP_put_arg3:
        case OP_set_arg0: case OP_set_arg1: case OP_set_arg2: case OP_set_arg3:
            if (!mapped)
                return 0;
            break;
        }
    }
    if (a < 0 || a >= b->var_count)
        return 0;
    if (b->var_ref_count) {
        for (i = 0; i < b->arg_count && !mapped; i++) {
            if (b->vardefs[i].is_captured)
                return 0;
        }
        if (b->vardefs[b->arg_count + a].is_captured)
            return 0;
    }
    for (pos = 0; pos < s->len; pos += size) {
        if (rv_pass_stop(s))
            return 0;
        op = bc[pos];
        size = short_opcode_info(op).size;
        idx = rv_named_local(bc + pos, op, &get);
        if (idx == -2)
            return 0;
        if (idx != a || pos == init)
            continue;
        if (!get)
            return 0;
        if (!fast && rv_lazy_fast(s, pos))
            fast = TRUE;
    }
    i = rv_loc(s, a);
    if (rv_far_slot(i))
        return 0;
    if (rv_has_callr(s, i))
        fast = TRUE;
    return fast ? i : 0; /* when every read is an escape there is nothing to gain */
}

/* qjs: the same for the array of a rest parameter r. It gets a local of its
   own, below those of b, which is undefined until a read needs the array:
   the slot of r itself has the first of its arguments. r is only read, no
   closure captures it, and its slot and the arguments after it have the
   values of entry as long as the frame runs. */
static void rv_lazy_rest(RVPass *s)
{
    JSFunctionBytecode *b = s->b;
    const uint8_t *bc = s->bc;
    int pos, op, size, r = b->arg_count - 1, init = -1, idx;
    BOOL get, fast = FALSE;

    if (b->func_kind != JS_FUNC_NORMAL || s->fold || s->wide || b->has_simple_parameter_list || r < 0 ||
        b->arg_count + 2 + s->var_count + 1 > 128 || (b->var_ref_count && b->vardefs[r].is_captured))
        return;
    for (pos = 0; pos < s->len; pos += size) {
        if (rv_pass_stop(s))
            return;
        op = bc[pos];
        size = short_opcode_info(op).size;
        if (op == OP_make_arg_ref)
            return;
        if (op == OP_rest) {
            if (init >= 0 || get_u16(bc + pos + 1) != r || pos + size >= s->len || s->leader[pos + size] ||
                rv_named_arg(bc + pos + size, bc[pos + size], &get) != r || get)
                return;
            init = pos + size;
            if (short_opcode_info(bc[init]).n_push && rv_lazy_fast(s, pos))
                fast = TRUE;
            continue;
        }
        idx = rv_named_arg(bc + pos, op, &get);
        if (idx == -2)
            return;
        if (idx != r || pos == init)
            continue;
        if (!get || init < 0)
            return;
        if (!fast && rv_lazy_fast(s, pos))
            fast = TRUE;
    }
    if (init < 0)
        return;
    if (rv_has_callr(s, rv_arg(s, r)))
        fast = TRUE;
    if (!fast)
        return;
    s->var_count++;
    s->lazy_args = -b->var_count - 1;
    s->lazy_from = rv_arg(s, r);
    s->lazy_first = r;
    s->lazy_rest = TRUE;
}

/* CALLR before the array_from at s->pos, when it is for a call that
   rv_callr_at knows. Its errors are those of the apply. */
static BOOL rv_callr(RVPass *s)
{
    int n, kind, q = rv_callr_at(s, s->pos, s->lazy_from, &n, &kind), w, pos = s->pos;
    RVMask m;

    if (!q || n > 255)
        return FALSE;
    rv_block_end(s, s->sp);
    w = rv_tslot(s, s->sp - n - (kind == RV_CALLR_NEW ? 2 : 1));
    rv_emit(s, RV_CALLR);
    rv_byte(s, w);
    rv_byte(s, n);
    rv_byte(s, kind);
    m = rv_owned(s, n + (kind == RV_CALLR_PLAIN ? 1 : 2));
    if (kind == RV_CALLR_NEW)
        rv_mask_set(&m, w - s->first_temp); /* as with NEW */
    s->pos = q - short_opcode_info(OP_apply).size;
    rv_throws(s, m);
    s->pos = pos;
    if (kind == RV_CALLR_NEW) {
        rv_emit(s, RV_CRES);
        rv_byte(s, w);
    }
    rv_emit(s, RV_GOTO);
    rv_jump_to(s, q);
    rv_throws(s, rv_owned(s, 0));
    return TRUE;
}

/* A call f(a, b, ...x), o.f(...x) or new C(...x) with at most two arguments
   before its only spread, the last, from the array_from at pos on: the
   offset after its apply, or 0. *ap: that of its append. No jump goes into
   it or out of it. */
static int rv_callv_at(RVPass *s, int pos, int *n, int *kind, int *ap)
{
    const uint8_t *bc = s->bc;
    int q = pos, i, d, k, at[4];

    if (s->fold || s->b->func_kind != JS_FUNC_NORMAL || bc[pos] != OP_array_from || s->depth[pos] < 0)
        return 0;
    *n = get_u16(bc + pos + 1);
    q += short_opcode_info(OP_array_from).size;
    if (*n > 2 || q >= s->len || s->leader[q] || bc[q] != OP_push_0 + *n)
        return 0;
    q++;
    if (q >= s->len || s->depth[q] < 0)
        return 0;
    d = s->depth[q] + 1;
    for (i = 0;; i++) {
        if (i > 24 || q >= s->len || s->depth[q] < d - 1 || s->leader[q])
            return 0;
        if (bc[q] == OP_append && s->depth[q] == d)
            break;
        switch (short_opcode_info(bc[q]).fmt) {
        case OP_FMT_label8: case OP_FMT_label16: case OP_FMT_label: case OP_FMT_label_u16:
        case OP_FMT_atom_label_u8: case OP_FMT_atom_label_u16:
            return 0;
        }
        q += short_opcode_info(bc[q]).size;
    }
    *ap = q;
    for (i = 0; i < 4; i++) {
        q += short_opcode_info(bc[q]).size;
        if (q >= s->len || s->depth[q] < 0 || s->leader[q])
            return 0;
        at[i] = q;
        if (bc[q] == OP_apply)
            break;
    }
    if (i < 1 || i > 3 || bc[at[0]] != OP_drop)
        return 0;
    k = get_u16(bc + q + 1);
    if (i == 1 && k == 1)
        *kind = RV_CALLR_NEW;
    else if (i == 2 && bc[at[1]] == OP_perm3)
        *kind = k ? RV_CALLR_NEW : RV_CALLR_METHOD;
    else if (i == 3 && bc[at[1]] == OP_undefined && bc[at[2]] == OP_swap && !k)
        *kind = RV_CALLR_PLAIN;
    else
        return 0;
    q += short_opcode_info(OP_apply).size;
    return q < s->len && s->depth[q] >= 0 ? q : 0;
}

/* a label after each call that CALLV can make */
static void rv_mark_callv(RVPass *s)
{
    int pos, q, n, kind, ap;
    for (pos = 0; pos < s->len;) {
        if (rv_pass_stop(s))
            return;
        if (s->bc[pos] == OP_array_from && (q = rv_callv_at(s, pos, &n, &kind, &ap)) != 0) {
            s->leader[q] |= RV_LEAD_JUMP;
            pos = q; /* one in the value would have a label there */
            continue;
        }
        pos += short_opcode_info(s->bc[pos]).size;
    }
}

/* The array_from at s->pos of a call for CALLV: nothing is made yet, and the
   value of the spread comes right after the arguments. */
static BOOL rv_callv_start(RVPass *s)
{
    int n, kind, ap, q = rv_callv_at(s, s->pos, &n, &kind, &ap);
    if (!q || !(s->leader[q] & RV_LEAD_JUMP) || n + 2 > s->sp)
        return FALSE;
    s->callv_at = ap;
    s->callv_pos = s->pos;
    s->callv_n = n;
    s->callv_kind = kind;
    s->skip_to = s->pos + short_opcode_info(OP_array_from).size + 1;
    return TRUE;
}

/* CALLV at the append of its call, and after it what leaves the stack as
   array_from and the push of n before the value do */
static void rv_callv(RVPass *s)
{
    int pos = s->pos, n = s->callv_n, kind = s->callv_kind, w, q, to;
    RVMask m;

    s->callv_at = 0;
    if (s->sp < n + (kind == RV_CALLR_PLAIN ? 2 : 3)) {
        rv_crafted(s);
        return;
    }
    rv_block_end(s, s->sp);
    w = rv_tslot(s, s->sp - n - (kind == RV_CALLR_NEW ? 3 : 2));
    rv_emit(s, RV_CALLV);
    rv_byte(s, w);
    rv_byte(s, n);
    rv_byte(s, kind);
    m = rv_owned(s, n + (kind == RV_CALLR_PLAIN ? 2 : 3));
    if (kind == RV_CALLR_NEW)
        rv_mask_set(&m, w - s->first_temp);
    for (q = pos; s->bc[q] != OP_apply;)
        q += short_opcode_info(s->bc[q]).size;
    s->pos = q;
    rv_throws(s, m);
    s->pos = pos;
    if (kind == RV_CALLR_NEW) {
        rv_emit(s, RV_CRES);
        rv_byte(s, w);
    }
    rv_emit(s, RV_GOTO);
    rv_jump_to(s, q + short_opcode_info(OP_apply).size);
    rv_throws(s, rv_owned(s, 0));

    to = rv_tslot(s, s->sp - 1 - n + 2);
    if (n < 2) {
        rv_emit(s, RV_TMOV);
        rv_byte(s, to);
        rv_byte(s, rv_tslot(s, s->sp - 1));
    }
    s->sp--;
    rv_window(s, s->bc + s->callv_pos, RV_W_ARRAY_FROM, n);
    m = rv_owned(s, n);
    rv_mask_set(&m, to - s->first_temp);
    s->pos = s->callv_pos;
    rv_throws(s, m);
    s->pos = pos;
    rv_window_end(s, n, 1);
    rv_push(s, RV_E_K, 0, rv_k(s, JS_NewInt32(NULL, n)));
    rv_materialize(s, s->sp - 1);
    rv_push(s, RV_E_TEMP, to, 0);
}

/* get_length of the arguments local of rv_lazy_args, the entry on top */
static void rv_arglen(RVPass *s)
{
    int d = rv_tslot(s, s->sp - 1);
    rv_emit(s, RV_ARGLEN);
    rv_byte(s, d);
    rv_byte(s, s->lazy_args);
    rv_throws(s, rv_owned(s, 1));
    s->sp--;
    rv_push(s, RV_E_TEMP, d, 0);
    rv_mark_dst(s, d);
}

/* get_array_el of it: the local, then the key */
static void rv_argget(RVPass *s)
{
    int k = rv_slot_of(s, s->sp - 1), d = rv_tslot(s, s->sp - 2);
    rv_emit(s, RV_ARGGET);
    rv_byte(s, d);
    rv_byte(s, s->lazy_args);
    rv_byte(s, k);
    rv_throws(s, rv_owned(s, 2));
    s->sp -= 2;
    rv_push(s, RV_E_TEMP, d, 0);
    rv_mark_dst(s, d);
}

/* a get of the arguments local of rv_lazy_args that rv_lazy_fast does not
   take: the object in a temp */
static void rv_argmat(RVPass *s)
{
    int d = rv_tslot(s, s->sp);
    rv_emit(s, RV_ARGMAT);
    rv_byte(s, d);
    rv_byte(s, s->lazy_args);
    rv_throws(s, rv_owned(s, 0));
    rv_push(s, RV_E_TEMP, d, 0);
    rv_mark_dst(s, d);
}

/* the entry i is the read of the arguments local of rv_lazy_args */
static BOOL rv_is_lazy_args(RVPass *s, int i)
{
    return s->lazy_args && s->st[i].kind == RV_E_SLOT && s->st[i].slot == s->lazy_args;
}
#elif RV_PART == RV_PART_PASS
    case OP_rest:
        if (s->lazy_args && s->lazy_rest) {
            /* nothing at entry: not the put_arg after it either, and a
               set_arg is the first read */
            s->skip_to = s->pos + 3 + short_opcode_info(s->bc[s->pos + 3]).size;
            s->args = TRUE;
            if (short_opcode_info(s->bc[s->pos + 3]).n_push) {
                if (rv_lazy_fast(s, s->pos))
                    rv_push(s, RV_E_SLOT, s->lazy_args, 0);
                else
                    rv_argmat(s);
            }
            break;
        }
        rv_args_pass(s, RV_ARGS_REST, get_u16(p + 1));
        break;
#elif RV_PART == RV_PART_RUN_FN
/* argument i of the frame F called with argc arguments */
static inline JSValueConst rv_arg_at(JSValue *F, const RVFunc *rf, int argc, int i)
{
    if (i < rf->arg_count)
        return F[-rf->fofs + 1 + i];
    return F[-rf->fofs - (argc - rf->arg_count) + (i - rf->arg_count)];
}

/* the arguments object of the frame F, as js_build_arguments makes it from
   the argv of JS_CallInternal. mapped: with the callee of a mapped one. */
static JSValue rv_build_arguments(JSContext *ctx, JSValue *F, const RVFunc *rf, int argc,
                                  BOOL mapped)
{
    JSValue val, *tab;
    JSProperty props[3];
    JSObject *p;
    int i, j, n;

    props[0].u.value = JS_NewInt32(ctx, argc); /* length */
    props[1].u.value = JS_DupValue(ctx, ctx->array_proto_values); /* Symbol.iterator */
    if (mapped) {
        props[2].u.value = JS_DupValue(ctx, F[-rf->fofs]); /* callee */
    } else {
        props[2].u.getset.getter = JS_VALUE_GET_OBJ(JS_DupValue(ctx, ctx->throw_type_error)); /* callee */
        props[2].u.getset.setter = JS_VALUE_GET_OBJ(JS_DupValue(ctx, ctx->throw_type_error)); /* callee */
    }
    val = JS_NewObjectFromShape(ctx, js_dup_shape(mapped ? ctx->mapped_arguments_shape : ctx->arguments_shape),
                                JS_CLASS_ARGUMENTS, props);
    if (JS_IsException(val))
        return val;
    p = JS_VALUE_GET_OBJ(val);
    tab = NULL;
    if (argc > 0) {
        tab = js_malloc(ctx, sizeof(tab[0]) * argc);
        if (!tab) {
            JS_FreeValue(ctx, val);
            return JS_EXCEPTION;
        }
        /* the flag is read every JS_COPY_POLL_KEYS arguments */
        for (i = 0; i < argc; i += n) {
            n = min_int(argc - i, JS_COPY_POLL_KEYS);
            if (i > 0 && js_poll_interrupts(ctx)) {
                p->u.array.u.values = tab;
                p->u.array.count = i;
                JS_FreeValue(ctx, val);
                return JS_EXCEPTION;
            }
            for (j = i; j < i + n; j++)
                tab[j] = JS_DupValue(ctx, rv_arg_at(F, rf, argc, j));
        }
    }
    p->u.array.u.values = tab;
    p->u.array.count = argc;
    return val;
}

/* the mapped arguments object of the frame F, as js_build_mapped_arguments
   makes it: the arguments below arg_count are var refs into the frame,
   made on its closure state (RV_SF), the others values, and callee the
   frame's function */
static JSValue rv_build_mapped_arguments(JSContext *ctx, JSValue *F, const RVFunc *rf,
                                         int argc)
{
    JSValue val;
    JSProperty props[3];
    JSVarRef **tab, *var_ref;
    JSObject *p;
    int i, j, n = min_int(argc, rf->arg_count);

    /* with no argument in a parameter there is nothing to share */
    if (n == 0)
        return rv_build_arguments(ctx, F, rf, argc, TRUE);
    props[0].u.value = JS_NewInt32(ctx, argc); /* length */
    props[1].u.value = JS_DupValue(ctx, ctx->array_proto_values); /* Symbol.iterator */
    props[2].u.value = JS_DupValue(ctx, F[-rf->fofs]); /* callee */
    val = JS_NewObjectFromShape(ctx, js_dup_shape(ctx->mapped_arguments_shape),
                                JS_CLASS_MAPPED_ARGUMENTS, props);
    if (JS_IsException(val))
        return val;
    p = JS_VALUE_GET_OBJ(val);
    tab = NULL;
    if (argc > 0) {
        tab = js_malloc(ctx, sizeof(tab[0]) * argc);
        if (!tab)
            goto fail;
        for (i = 0; i < n; i++) {
            var_ref = get_var_ref(ctx, RV_SF(F), i, TRUE);
            if (!var_ref)
                goto fail1;
            tab[i] = var_ref;
        }
        /* the flag is read every 1,024 arguments: each makes a var ref, an
           allocation of about 15 ticks, where a copy is about one */
        for (i = n; i < argc; i++) {
            var_ref = NULL;
            if (likely((i & 1023) != 1023) ||
                !js_poll_interrupts(ctx))
                var_ref = js_create_var_ref(ctx, FALSE);
            if (!var_ref) {
            fail1:
                for (j = 0; j < i; j++)
                    free_var_ref(ctx->rt, tab[j]);
                js_free(ctx, tab);
                goto fail;
            }
            var_ref->value = JS_DupValue(ctx, rv_arg_at(F, rf, argc, i));
            tab[i] = var_ref;
        }
    }
    p->u.array.u.var_refs = tab;
    p->u.array.count = argc;
    return val;
 fail:
    JS_FreeValue(ctx, val);
    return JS_EXCEPTION;
}

/* the array of rest, the arguments from first, as js_create_array makes it
   for OP_rest */
static JSValue rv_build_rest(JSContext *ctx, JSValue *F, const RVFunc *rf, int argc,
                             int first)
{
    JSValue obj;
    JSObject *p;
    int i, j, n, len;

    first = min_int(first, argc);
    len = argc - first;
    obj = JS_NewArray(ctx);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    if (len > 0) {
        p = JS_VALUE_GET_OBJ(obj);
        if (expand_fast_array(ctx, p, len) < 0) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        /* the flag is read every JS_COPY_POLL_KEYS arguments: a stop
           leaves the array with those copied so far */
        for (i = 0; i < len; i += n) {
            n = min_int(len - i, JS_COPY_POLL_KEYS);
            if (i > 0 && js_poll_interrupts(ctx)) {
                p->u.array.count = i;
                set_value(ctx, &p->prop[0].u.value, JS_NewInt32(ctx, i));
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
            for (j = i; j < i + n; j++)
                p->u.array.u.values[j] = JS_DupValue(ctx, rv_arg_at(F, rf, argc, first + j));
        }
        p->u.array.count = len;
        set_value(ctx, &p->prop[0].u.value, JS_NewInt32(ctx, len));
    }
    return obj;
}

/* the arguments object of rv_lazy_args for the frame F with the header h,
   mapped or not as the function's code makes it at entry, or the rest
   array */
static JSValue rv_build_lazy(JSContext *ctx, JSValue *F, RVHeader *h)
{
    if (h->rf->lazy_rest)
        return rv_build_rest(ctx, F, h->rf, h->argc, h->rf->lazy_first);
    if (rv_args_mapped(h->rf->b))
        return rv_build_mapped_arguments(ctx, F, h->rf, h->argc);
    return rv_build_arguments(ctx, F, h->rf, h->argc, FALSE);
}

/* the length of that object as it is made */
static inline int rv_lazy_len(const RVHeader *h)
{
    return max_int(h->argc - h->rf->lazy_first, 0);
}

/* the slow side of ARGLEN, ip at d a: the length of the object built in
   the local, which a script may have redefined, else the count */
static no_inline __exception int rv_arglen_slow(JSContext *ctx, JSValue *F, const uint8_t *ip)
{
    JSValue v;
    if (RV_INJ_HIT(ctx))
        return -1;
    if (JS_IsUndefined(F[(int8_t)ip[1]])) {
        v = JS_NewInt32(ctx, rv_lazy_len((RVHeader *)F));
    } else {
        v = JS_GetProperty(ctx, F[(int8_t)ip[1]], JS_ATOM_length);
        if (JS_IsException(v))
            return -1;
    }
    rv_put(ctx, F, (int8_t)ip[0], v);
    return 0;
}

/* the slow side of ARGGET, ip at d a key, the key taken: an argument read
   from the frame, or the get of the key on the object, which is built into
   the local first if it is not there. It is built once in a call, with the
   values of entry (rv_lazy_args), and stored only whole: a getter the get
   runs may keep it and change it, and every later read of the call sees
   that. */
static no_inline __exception int rv_argget_slow(JSContext *ctx, JSValue *F, const uint8_t *ip)
{
    RVHeader *h = (RVHeader *)F;
    JSValue *pa = &F[(int8_t)ip[1]], key, v;
    key = rv_take(ctx, F, (int8_t)ip[2]);
    if (RV_INJ_HIT(ctx)) {
        JS_FreeValue(ctx, key);
        return -1;
    }
    if (JS_IsUndefined(*pa)) {
        if (JS_VALUE_GET_TAG(key) == JS_TAG_INT) {
            uint32_t k = JS_VALUE_GET_INT(key);
            if (k < (uint32_t)rv_lazy_len(h)) {
                rv_put(ctx, F, (int8_t)ip[0],
                       JS_DupValue(ctx, rv_arg_at(F, h->rf, h->argc, h->rf->lazy_first + k)));
                return 0;
            }
            /* past the end of an array there is nothing */
            if (h->rf->lazy_rest && k <= INT32_MAX && js_proto_no_elements(ctx->array_shape->proto)) {
                rv_put(ctx, F, (int8_t)ip[0], JS_UNDEFINED);
                return 0;
            }
        }
        v = rv_build_lazy(ctx, F, h);
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, key);
            return -1;
        }
        *pa = v;
    }
    v = JS_GetPropertyValue(ctx, *pa, key);
    if (JS_IsException(v))
        return -1;
    rv_put(ctx, F, (int8_t)ip[0], v);
    return 0;
}

/* ARGMAT, ip at d a: the object of the local, built there first if it is
   not there, with the values of entry (rv_lazy_args). Nothing here runs
   JS. */
static no_inline __exception int rv_argmat_slow(JSContext *ctx, JSValue *F, const uint8_t *ip)
{
    RVHeader *h = (RVHeader *)F;
    JSValue *pa = &F[(int8_t)ip[1]], v;
    if (RV_INJ_HIT(ctx))
        return -1;
    if (JS_IsUndefined(*pa)) {
        v = rv_build_lazy(ctx, F, h);
        if (JS_IsException(v))
            return -1;
        *pa = v;
    }
    rv_put(ctx, F, (int8_t)ip[0], JS_DupValue(ctx, *pa));
    return 0;
}

/* ARGS, ip at d kind first16. Nothing here runs JS. */
static no_inline __exception int rv_args(JSContext *ctx, JSValue *F, const uint8_t *ip)
{
    RVHeader *h = (RVHeader *)F;
    JSValue v;

    if (RV_INJ_HIT(ctx))
        return -1;
    switch (ip[1]) {
    case RV_ARGS_PLAIN:
        v = rv_build_arguments(ctx, F, h->rf, h->argc, FALSE);
        break;
    case RV_ARGS_MAPPED:
        v = rv_build_mapped_arguments(ctx, F, h->rf, h->argc);
        break;
    default:
        v = rv_build_rest(ctx, F, h->rf, h->argc, get_u16(ip + 2));
        break;
    }
    if (JS_IsException(v))
        return -1;
    rv_put(ctx, F, (int8_t)ip[0], v);
    return 0;
}
/* CALLMA, ip at w a drop, the CALLM or CALLMD w 2 that follows it ending
   at end: the call of f.apply(t, arguments) of a function whose arguments
   object is not built yet (rv_lazy_args), with W[-1] f, W[0] what was read
   for its apply and W[1] t, W[2] not set yet. When W[0] is
   Function.prototype.apply of this realm, f a converted function of
   bytecode of this realm and the call could go into the loop from here,
   the loop calls f with this t and the frame's own arguments, as apply
   would call it with the values of the object: the arguments of F, read
   in place (rv_arg_at, the parameters as they are now, as the mapped
   object shows them), go into the window as the arguments of the call,
   and f is entered through the slow entry (rv_enter_args) with RV_DST_APPLY
   and the result and the return of the CALLM. apply is kept in W[-1], the
   slot of the result, until the frame of f returns or is left
   (rv_apply_unpark), and a stack trace shows its frame there
   (rv_frame_apply), as it showed the frame of the C call of apply. Returns
   the frame of f. Otherwise the object is built into the local, if it is
   not there, and W[2] gets it: F is returned, and the CALLM makes the
   call as before. NULL: out of memory there. */
static JSValue *rv_enter_args(JSContext *ctx, JSValue *F, const uint8_t *pc,
                              JSValue *W, int argc, JSValue this_v, int dst);

static no_inline JSValue *rv_callma(JSContext *ctx, JSValue *F, const uint8_t *ip,
                                    const uint8_t *end)
{
    JSRuntime *rt = ctx->rt;
    RVHeader *h = (RVHeader *)F;
    JSValue *W = F + (int8_t)ip[0], *pa = &F[(int8_t)ip[1]], this_v, v;
    JSObject *p;
    const RVFunc *rf;
    int argc = rv_lazy_len(h), i, dst;

    if (JS_IsUndefined(*pa) && JS_VALUE_GET_TAG(W[0]) == JS_TAG_OBJECT &&
        JS_VALUE_GET_TAG(W[-1]) == JS_TAG_OBJECT && !RV_INJ_ARMED) {
        p = JS_VALUE_GET_OBJ(W[0]);
        if (p->class_id != JS_CLASS_C_FUNCTION ||
            p->u.cfunc.cproto != JS_CFUNC_generic_magic ||
            p->u.cfunc.c_function.generic_magic != js_function_apply ||
            p->u.cfunc.magic != 0 || p->u.cfunc.realm != ctx)
            goto generic;
        p = JS_VALUE_GET_OBJ(W[-1]);
        if (p->class_id != JS_CLASS_BYTECODE_FUNCTION ||
            p->u.func.function_bytecode->realm != ctx)
            goto generic;
        rf = p->u.func.function_bytecode->rv;
        /* not converted yet or refused, too many arguments for apply
           (build_arg_list), no room in the segment, and the checks of the
           entry of JS_CallInternal */
        if (rf->arg_count < 0 || argc > JS_MAX_LOCAL_VARS ||
            (uint8_t *)(W + (argc > rf->arg_count ? argc + 1 : 0)) + rf->room_b >
            (uint8_t *)rt->rv_end ||
            poll_flag(&rt->interrupt_flag) || js_uncatchable_pending(rt) ||
            rt->call_depth >= rt->max_call_depth)
            goto generic;
        this_v = W[1];
        v = W[0];
        W[0] = W[-1];
        W[-1] = v;
        for (i = 0; i < argc; i++)
            W[1 + i] = JS_DupValue(ctx, rv_arg_at(F, h->rf, h->argc, h->rf->lazy_first + i));
        dst = ip[2] ? RV_DST_DROP : (int8_t)ip[0] - 1;
        rt->call_depth++;
        F = rv_enter_args(ctx, F, end, W, argc, this_v, dst);
        ((RVHeader *)F)->dst |= RV_DST_APPLY;
        return F;
    }
 generic:
    if (RV_INJ_HIT(ctx))
        return NULL;
    if (JS_IsUndefined(*pa)) {
        v = rv_build_lazy(ctx, F, h);
        if (JS_IsException(v))
            return NULL;
        *pa = v;
    }
    W[2] = JS_DupValue(ctx, *pa);
    return F;
}

/* whether the spread of an array without properties of its own only reads
   its elements: nobody has replaced its iterator or the next of that one */
static BOOL rv_spread_plain(JSContext *ctx)
{
    JSObject *p = ctx->array_shape->proto;
    JSShapeProperty *prs;
    JSProperty *pr;

    prs = find_own_property(&pr, p, JS_ATOM_Symbol_iterator);
    if (!prs || (prs->flags & JS_PROP_TMASK) || JS_VALUE_GET_TAG(pr->u.value) != JS_TAG_OBJECT ||
        JS_VALUE_GET_OBJ(pr->u.value) != JS_VALUE_GET_OBJ(ctx->array_proto_values))
        return FALSE;
    p = JS_VALUE_GET_OBJ(ctx->class_proto[JS_CLASS_ARRAY_ITERATOR]);
    prs = find_own_property(&pr, p, JS_ATOM_next);
    if (!prs || (prs->flags & JS_PROP_TMASK) || JS_VALUE_GET_TAG(pr->u.value) != JS_TAG_OBJECT)
        return FALSE; /* not made yet, or a getter */
    p = JS_VALUE_GET_OBJ(pr->u.value);
    return p->class_id == JS_CLASS_C_FUNCTION && p->u.cfunc.cproto == JS_CFUNC_iterator_next &&
        p->u.cfunc.c_function.iterator_next == js_array_iterator_next;
}

/* CALLR, ip at w n kind, its end at pc: the frame of the function when the
   loop can enter it here, or NULL with nothing done: the code after it makes
   the call then. */
static no_inline JSValue *rv_callr_run(JSContext *ctx, JSValue *F, const uint8_t *ip, const uint8_t *pc)
{
    JSRuntime *rt = ctx->rt;
    RVHeader *h = (RVHeader *)F;
    JSValue *W = F + (int8_t)ip[0], this_v = JS_UNDEFINED;
    JSObject *p;
    const RVFunc *rf;
    int n = ip[1], count = rv_lazy_len(h), argc = n + count, i, dst = (int8_t)ip[0];

    if (ip[2] == RV_CALLR_NEW || !JS_IsUndefined(F[h->rf->lazy]) ||
        JS_VALUE_GET_TAG(W[0]) != JS_TAG_OBJECT || RV_INJ_ARMED)
        return NULL;
    p = JS_VALUE_GET_OBJ(W[0]);
    if (p->class_id != JS_CLASS_BYTECODE_FUNCTION || p->u.func.function_bytecode->realm != ctx)
        return NULL;
    rf = p->u.func.function_bytecode->rv;
    /* as rv_callma */
    if (rf->arg_count < 0 || argc > JS_MAX_LOCAL_VARS ||
        (uint8_t *)(W + (argc > rf->arg_count ? argc + 1 : 0)) + rf->room_b > (uint8_t *)rt->rv_end ||
        poll_flag(&rt->interrupt_flag) || js_uncatchable_pending(rt) ||
        rt->call_depth >= rt->max_call_depth || !rv_spread_plain(ctx))
        return NULL;
    for (i = 0; i < count; i++)
        W[1 + n + i] = JS_DupValue(ctx, rv_arg_at(F, h->rf, h->argc, h->rf->lazy_first + i));
    if (ip[2] == RV_CALLR_METHOD) {
        this_v = W[-1];
        dst--;
    }
    rt->call_depth++;
    return rv_enter_args(ctx, F, pc, W, argc, this_v, dst);
}

#define RV_CALLV_MAX 1024 /* the most elements that CALLV spreads */

/* the call of CALLV with a function that the loop does not enter here, with
   an array that can be spread. -1 on an exception, with the operands freed. */
static no_inline __exception int rv_callv_c(JSContext *ctx, JSValue *F, const uint8_t *ip,
                                            const uint8_t *pc)
{
    JSRuntime *rt = ctx->rt;
    JSStackFrame *sf = rt->current_stack_frame;
    JSValue *W = F + (int8_t)ip[0], *av = W + 1, this_v, v;
    int n = ip[1], argc, i, count, fast = RV_FAST_NONE;
    JSObject *p = JS_VALUE_GET_OBJ(W[1 + n]);

    count = p->u.array.count;
    argc = n + count;
    this_v = ip[2] == RV_CALLR_METHOD ? W[-1] : JS_UNDEFINED;
    if ((uint8_t *)(av + argc) > (uint8_t *)rt->rv_end) {
        av = js_malloc(ctx, argc * sizeof(JSValue));
        if (!av) {
            for (i = ip[2] == RV_CALLR_METHOD ? -1 : 0; i <= n + 1; i++)
                JS_FreeValue(ctx, W[i]);
            return -1;
        }
        memcpy(av, W + 1, n * sizeof(JSValue));
    } else {
        fast = JS_VALUE_GET_OBJ(W[0])->rv_fast;
    }
    for (i = 0; i < count; i++)
        av[n + i] = JS_DupValue(ctx, p->u.array.u.values[i]);
    JS_FreeValue(ctx, JS_MKPTR(JS_TAG_OBJECT, p));
    rt->rv_top = W + 1 + (av == W + 1 ? argc : 0);
    sf->cur_pc = pc;
    sf->cur_sp = F;
    if (fast != RV_FAST_NONE && !JS_IsUninitialized(v = rv_fast_fns[fast](ctx, W, argc, this_v)))
        ;
    else if (js_call_c_direct_ok(rt, W[0]))
        v = js_call_c_direct(ctx, W[0], this_v, argc, av);
    else
        v = JS_CallInternal(ctx, W[0], this_v, JS_UNDEFINED, argc, av, 0);
    for (i = 0; i < argc; i++)
        JS_FreeValue(ctx, av[i]);
    if (av != W + 1)
        js_free(ctx, av);
    JS_FreeValue(ctx, W[0]);
    JS_FreeValue(ctx, this_v);
    if (JS_IsException(v))
        return -1;
    W[ip[2] == RV_CALLR_METHOD ? -1 : 0] = v;
    return 0;
}

/* whether v is an array that CALLV can spread */
static BOOL rv_callv_array(JSContext *ctx, JSValueConst v)
{
    JSObject *p;
    if (JS_VALUE_GET_TAG(v) != JS_TAG_OBJECT)
        return FALSE;
    p = JS_VALUE_GET_OBJ(v);
    return p->shape == ctx->array_shape && p->class_id == JS_CLASS_ARRAY && p->fast_array &&
        p->u.array.count <= RV_CALLV_MAX && JS_VALUE_GET_TAG(p->prop[0].u.value) == JS_TAG_INT &&
        JS_VALUE_GET_INT(p->prop[0].u.value) == p->u.array.count && rv_spread_plain(ctx);
}

/* CALLV, ip at w n kind, its end at pc: the frame that the loop goes on in,
   F when the call is done, NULL with nothing done when the code after it
   makes the call, or with *err set. */
static no_inline JSValue *rv_callv_run(JSContext *ctx, JSValue *F, const uint8_t *ip,
                                       const uint8_t *pc, BOOL *err)
{
    JSRuntime *rt = ctx->rt;
    JSValue *W = F + (int8_t)ip[0], this_v = JS_UNDEFINED, a = W[1 + ip[1]];
    const RVFunc *rf;
    JSObject *p, *pa;
    int n = ip[1], argc, i, dst = (int8_t)ip[0];

    *err = FALSE;
    if (ip[2] == RV_CALLR_NEW || JS_VALUE_GET_TAG(W[0]) != JS_TAG_OBJECT || RV_INJ_ARMED ||
        !rv_callv_array(ctx, a))
        return NULL;
    p = JS_VALUE_GET_OBJ(W[0]);
    if (p->class_id == JS_CLASS_C_FUNCTION) {
        *err = rv_callv_c(ctx, F, ip, pc) < 0;
        return *err ? NULL : F;
    }
    if (p->class_id != JS_CLASS_BYTECODE_FUNCTION || p->u.func.function_bytecode->realm != ctx)
        return NULL;
    rf = p->u.func.function_bytecode->rv;
    pa = JS_VALUE_GET_OBJ(a);
    argc = n + pa->u.array.count;
    /* as rv_callma */
    if (rf->arg_count < 0 ||
        (uint8_t *)(W + (argc > rf->arg_count ? argc + 1 : 0)) + rf->room_b > (uint8_t *)rt->rv_end ||
        poll_flag(&rt->interrupt_flag) || js_uncatchable_pending(rt) ||
        rt->call_depth >= rt->max_call_depth)
        return NULL;
    for (i = 0; i < argc - n; i++)
        W[1 + n + i] = JS_DupValue(ctx, pa->u.array.u.values[i]);
    JS_FreeValue(ctx, a);
    if (ip[2] == RV_CALLR_METHOD) {
        this_v = W[-1];
        dst--;
    }
    rt->call_depth++;
    return rv_enter_args(ctx, F, pc, W, argc, this_v, dst);
}
#elif RV_PART == RV_PART_RUN
 rv_ARGS:
    ip = pc; pc += 4;
    if (rv_args(ctx, F, ip))
        goto rv_exception;
    RV_NEXT();

    /* the arguments local of rv_lazy_args: the count and the arguments of
       the frame while it is undefined, the rest in the slow sides */
 rv_ARGLEN:
    ip = pc; pc += 2;
    if (likely(JS_IsUndefined(RV_R(ip[1]))) && !RV_INJ_ARMED) {
        RV_PUTD(ip[0], JS_NewInt32(ctx, rv_lazy_len((RVHeader *)F)));
        RV_NEXT();
    }
    RV_SYNC_TOP();
    if (rv_arglen_slow(ctx, F, ip))
        goto rv_exception;
    RV_NEXT();

 rv_ARGGET:
    ip = pc; pc += 3;
    {
        JSValue key = RV_R(ip[2]);
        RVHeader *h = (RVHeader *)F;
        if (likely(JS_IsUndefined(RV_R(ip[1])) && JS_VALUE_GET_TAG(key) == JS_TAG_INT &&
                   (uint32_t)JS_VALUE_GET_INT(key) < (uint32_t)rv_lazy_len(h)) && !RV_INJ_ARMED) {
            RV_PUTD(ip[0], JS_DupValue(ctx, rv_arg_at(F, h->rf, h->argc, h->rf->lazy_first +
                                                      JS_VALUE_GET_INT(key))));
            RV_NEXT();
        }
    }
    RV_SYNC_TOP();
    if (rv_argget_slow(ctx, F, ip))
        goto rv_exception;
    RV_NEXT();

 rv_ARGMAT:
    ip = pc; pc += 2;
    RV_SYNC_TOP();
    if (rv_argmat_slow(ctx, F, ip))
        goto rv_exception;
    RV_NEXT();

    /* the CALLM after it makes the call, or the frame of f runs */
 rv_CALLMA:
    ip = pc; pc += 3;
    RV_SYNC_TOP();
    W = rv_callma(ctx, F, ip, pc + 3);
    if (unlikely(!W))
        goto rv_exception;
    if (W != F) {
        poll_count(POLL_WEIGHT);
        F = W;
        pc = ((RVHeader *)F)->rf->code;
    }
    RV_NEXT();

 rv_CALLR:
    ip = pc; pc += 3;
    RV_SYNC_TOP();
    W = rv_callr_run(ctx, F, ip, pc);
    if (W) {
        poll_count(POLL_WEIGHT);
        F = W;
        pc = ((RVHeader *)F)->rf->code;
    } else {
        /* past the CRES and the GOTO */
        pc += ip[2] == RV_CALLR_NEW ? 5 : 3;
    }
    RV_NEXT();

 rv_CALLV:
    {
        BOOL err;
        ip = pc; pc += 3;
        RV_SYNC_TOP();
        W = rv_callv_run(ctx, F, ip, pc, &err);
        if (err)
            goto rv_exception;
        if (!W) {
            pc += ip[2] == RV_CALLR_NEW ? 5 : 3;
        } else if (W != F) {
            poll_count(POLL_WEIGHT);
            F = W;
            pc = ((RVHeader *)F)->rf->code;
        }
    }
    RV_NEXT();
#endif

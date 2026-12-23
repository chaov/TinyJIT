/* Lower the bytecode CFG on the VM's own JSValue stack. External
   entries take the actual stack top. Internal edges update that top
   and jump past the target prologue. */
#include "baseline-ops.inc"

enum { BASELINE_LIMIT = 1024 };
enum { BL_CONTINUE, BL_THROW, BL_RETURN };

typedef struct {
    JSContext *ctx;
    JSFunctionBytecode *b;
    JSStackFrame *sf;
    JSValueConst receiver;
    JSValue ret;
    uint16_t *hints;
    JSValue *stack_base, *exit_base;
} BaselineFrame;
typedef sljit_sw (SLJIT_FUNC *BaselineEntry)(BaselineFrame *, JSValue *);

static bool baseline_stopped(JSRuntime *rt)
{
    return rt->jit_mode != JS_JIT_ON || rt->jit_mapped > rt->jit_cache_limit ||
           check_dump_flag(rt, JS_DUMP_BYTECODE_STEP);
}

static sljit_sw SLJIT_FUNC baseline_runtime(BaselineFrame *f, JSValue *sp, sljit_sw offset)
{
    JSContext *ctx = f->ctx;
    const uint8_t *pc = f->b->byte_code_buf + offset;
    int op = *pc;
    JSValue val;

    switch (op) {
    case OP_get_field: case OP_get_field2: case OP_get_length: {
        JSAtom atom = op == OP_get_length ? JS_ATOM_length : get_u32(pc + 1);
        JSValue obj = sp[-1];
        uint16_t *hint = &f->hints[offset];
        if (likely(JS_IsObject(obj))) {
            JSObject *p = JS_VALUE_GET_OBJ(obj);
            JSShape *shape = p->shape;
            unsigned i = (unsigned)*hint - 1;
            if (i < shape->prop_count) {
                JSShapeProperty *prd = &get_shape_prop(shape)[i];
                if (prd->atom == atom && !(prd->flags & JS_PROP_TMASK)) {
                    val = js_dup(p->prop[i].u.value);
                    goto field_done;
                }
            }
            JSProperty *pr;
            JSShapeProperty *prd = find_own_property(&pr, p, atom);
            if (prd && !(prd->flags & JS_PROP_TMASK)) {
                int index = pr - p->prop;
                if (index < UINT16_MAX)
                    *hint = index + 1;
                val = js_dup(pr->u.value);
                goto field_done;
            }
        }
        f->sf->cur_pc = f->b->byte_code_buf + offset + short_opcode_info(op).size;
        val = JS_GetPropertyInternal(ctx, obj, atom, obj, false);
        if (unlikely(JS_IsException(val)))
            return 1;
    field_done:
        if (op == OP_get_field2) {
            *sp = val;
        } else {
            JS_FreeValue(ctx, obj);
            sp[-1] = val;
        }
        break;
    }
    case OP_push_atom_value:
        *sp = JS_AtomToValue(ctx, get_u32(pc + 1));
        break;
    case OP_put_field: {
        JSValue obj = sp[-2];
        f->sf->cur_pc = f->b->byte_code_buf + offset + 5;
        int rc = JS_SetPropertyInternal2(ctx, obj, get_u32(pc + 1), sp[-1], obj, JS_PROP_THROW_STRICT);
        JS_FreeValue(ctx, obj);
        if (rc < 0)
            return 1;
        break;
    }
    case OP_get_array_el: case OP_get_array_el2: {
        JSValue obj = sp[-2], key = sp[-1];
        if (JS_IsObject(obj) && JS_VALUE_GET_TAG(key) == JS_TAG_INT) {
            JSObject *p = JS_VALUE_GET_OBJ(obj);
            uint32_t index = JS_VALUE_GET_INT(key);
            if (p->class_id == JS_CLASS_ARRAY && index < p->u.array.count) {
                val = js_dup(p->u.array.u.values[index]);
                goto index_done;
            }
            if (js_get_fast_array_element(ctx, p, index, &val))
                goto index_done;
        }
        f->sf->cur_pc = f->b->byte_code_buf + offset + 1;
        val = JS_GetPropertyValue(ctx, obj, key);
    index_done:
        if (op == OP_get_array_el) {
            JS_FreeValue(ctx, obj);
            sp[-2] = val;
        } else {
            sp[-1] = val;
        }
        if (JS_IsException(val))
            return 1;
        break;
    }
    case OP_is_undefined: case OP_is_null: case OP_is_undefined_or_null: {
        int tag = JS_VALUE_GET_TAG(sp[-1]);
        bool undefined = tag == JS_TAG_UNDEFINED, null = tag == JS_TAG_NULL;
        bool result = op == OP_is_undefined ? undefined : op == OP_is_null ? null : undefined || null;
        JS_FreeValue(ctx, sp[-1]);
        sp[-1] = js_bool(result);
        break;
    }
    case OP_lnot:
        sp[-1] = js_bool(!JS_ToBoolFree(ctx, sp[-1]));
        break;
    case OP_strict_eq: case OP_strict_neq:
        js_strict_eq_slow(ctx, sp, op == OP_strict_neq);
        break;
    case OP_lt: case OP_lte: case OP_gt: case OP_gte:
        f->sf->cur_pc = f->b->byte_code_buf + offset + 1;
        if (js_relational_slow(ctx, sp, op))
            return 1;
        break;
    case OP_add: case OP_sub:
        if (JS_VALUE_IS_BOTH_INT(sp[-2], sp[-1])) {
            int64_t a = JS_VALUE_GET_INT(sp[-2]), b = JS_VALUE_GET_INT(sp[-1]);
            int64_t result = op == OP_add ? a + b : a - b;
            sp[-2] = result < INT32_MIN || result > INT32_MAX ? js_float64(result) : js_int32(result);
        } else {
            f->sf->cur_pc = f->b->byte_code_buf + offset + 1;
            if (op == OP_add ? js_add_slow(ctx, sp) : js_binary_arith_slow(ctx, sp, op))
                return 1;
        }
        break;
    case OP_get_var:
        f->sf->cur_pc = f->b->byte_code_buf + offset + 5;
        val = JS_GetGlobalVar(ctx, get_u32(pc + 1), true);
        if (unlikely(JS_IsException(val)))
            return 1;
        *sp = val;
        break;
    case OP_call0: case OP_call1: case OP_call2: case OP_call3:
    case OP_call: case OP_tail_call: case OP_call_method: case OP_tail_call_method: {
        bool method = op == OP_call_method || op == OP_tail_call_method;
        bool tail = op == OP_tail_call || op == OP_tail_call_method;
        int argc = op >= OP_call0 ? op - OP_call0 : get_u16(pc + 1);
        JSValue *args = sp - argc;
        f->sf->cur_pc = f->b->byte_code_buf + offset + short_opcode_info(op).size;
        val = js_call_ordinary(ctx, args[-1], method ? args[-2] : JS_UNDEFINED, argc, vc(args), 0);
        if (unlikely(JS_IsException(val)))
            return 1;
        if (tail) {
            f->ret = val;
            return 0;
        }
        args -= method ? 2 : 1;
        for (JSValue *p = args; p < sp; p++)
            JS_FreeValue(ctx, *p);
        *args = val;
        break;
    }
    case OP_push_this:
        val = unsafe_unconst(f->receiver);
        if (f->b->is_strict_mode || JS_IsObject(val)) {
            val = js_dup(val);
        } else if (JS_IsNull(val) || JS_IsUndefined(val)) {
            val = js_dup(ctx->global_obj);
        } else {
            val = JS_ToObject(ctx, val);
            if (unlikely(JS_IsException(val)))
                return 1;
        }
        *sp = val;
        break;
    case OP_get_var_ref_check: {
        int i = get_u16(pc + 1);
        JSObject *fn = JS_VALUE_GET_OBJ(f->sf->cur_func);
        val = *fn->u.func.var_refs[i]->pvalue;
        if (unlikely(JS_IsUninitialized(val))) {
            JS_ThrowReferenceErrorUninitialized2(ctx, f->b, i, true);
            return 1;
        }
        *sp = js_dup(val);
        break;
    }
    case OP_drop: case OP_nip:
        JS_FreeValue(ctx, sp[op == OP_drop ? -1 : -2]);
        if (op == OP_nip)
            sp[-2] = sp[-1];
        break;
    default: {
        int i;
        bool keep;
        if (op == OP_put_loc || op == OP_set_loc || op == OP_put_loc8 || op == OP_set_loc8) {
            i = short_opcode_info(op).size == 2 ? pc[1] : get_u16(pc + 1);
            keep = op == OP_set_loc || op == OP_set_loc8;
        } else {
            i = (op - OP_put_loc0) % 4;
            keep = op >= OP_set_loc0;
        }
        set_value(ctx, f->sf->var_buf + i, keep ? js_dup(sp[-1]) : sp[-1]);
        break;
    }
    }
    return baseline_stopped(ctx->rt) ? 2 : 0;
}

_Static_assert(sizeof(JSValue) == 16 && offsetof(JSValue, tag) == 8,
               "Baseline expects the 64-bit QuickJS value layout");

#define BL_STACK SLJIT_S1
#define BL_VARS SLJIT_S2
#define BL_ARGS SLJIT_S3

/* S1 is the active block's incoming top. Report it on every exit
   because it can differ from the VM's top on entry into the mapping. */
static void baseline_leave(struct sljit_compiler *c, int pc, int depth, int action)
{
    sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(SLJIT_S0), offsetof(BaselineFrame, exit_base),
                   BL_STACK, 0);
    int status = (action << 28) | (pc << 16) | (uint16_t)depth;
    sljit_emit_return(c, SLJIT_MOV, SLJIT_IMM, status);
}

static void baseline_copy(struct sljit_compiler *c, int dst, int src, int where, bool dup)
{
    sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(src), where);
    sljit_emit_op1(c, SLJIT_MOV, SLJIT_R1, 0, SLJIT_MEM1(src), where + 8);
    if (dup) {
        struct sljit_jump *immediate = sljit_emit_cmp(c, SLJIT_LESS | SLJIT_32,
            SLJIT_R1, 0, SLJIT_IMM, JS_TAG_FIRST);
        int ref = (int)offsetof(JSMallocBlockHeader, ref_count) -
                  (int)offsetof(JSMallocBlockHeader, user_data);
#ifdef QJS_ENABLE_REF_COUNT_SATURATION
        struct sljit_jump *saturated = sljit_emit_cmp(c, SLJIT_EQUAL | SLJIT_32,
            SLJIT_MEM1(SLJIT_R0), ref, SLJIT_IMM, INT_MAX);
#endif
        sljit_emit_op2(c, SLJIT_ADD32, SLJIT_MEM1(SLJIT_R0), ref,
                       SLJIT_MEM1(SLJIT_R0), ref, SLJIT_IMM, 1);
        struct sljit_label *out = sljit_emit_label(c);
#ifdef QJS_ENABLE_REF_COUNT_SATURATION
        sljit_set_label(saturated, out);
#endif
        sljit_set_label(immediate, out);
    }
    sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(BL_STACK), dst, SLJIT_R0, 0);
    sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(BL_STACK), dst + 8, SLJIT_R1, 0);
}

static void baseline_imm(struct sljit_compiler *c, int dst, JSValueConst val)
{
    sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(BL_STACK), dst, SLJIT_IMM, val.u.uint64);
    sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(BL_STACK), dst + 8, SLJIT_IMM, val.tag);
}

/* Primitive tests and integer arithmetic leave the real operands
   untouched on a miss, so the VM helper owns the same input values. */
static struct sljit_jump *baseline_primitive(struct sljit_compiler *c, int op, int sp)
{
    int cond;
    if (op == OP_lnot || op == OP_is_undefined || op == OP_is_null ||
        op == OP_is_undefined_or_null) {
        sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R0, 0, SLJIT_MEM1(BL_STACK), sp - 8);
        struct sljit_jump *slow;
        int imm;
        if (op == OP_lnot) {
            slow = sljit_emit_cmp(c, SLJIT_GREATER | SLJIT_32, SLJIT_R0, 0,
                                  SLJIT_IMM, JS_TAG_UNDEFINED);
            sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R0, 0, SLJIT_MEM1(BL_STACK), sp - 16);
            imm = 0;
            cond = SLJIT_EQUAL;
        } else {
            slow = sljit_emit_cmp(c, SLJIT_GREATER_EQUAL | SLJIT_32, SLJIT_R0, 0,
                                  SLJIT_IMM, JS_TAG_FIRST);
            cond = SLJIT_EQUAL;
            imm = op == OP_is_undefined ? JS_TAG_UNDEFINED : JS_TAG_NULL;
            if (op == OP_is_undefined_or_null) {
                sljit_emit_op2(c, SLJIT_SUB32, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, JS_TAG_NULL);
                cond = SLJIT_LESS_EQUAL;
                imm = JS_TAG_UNDEFINED - JS_TAG_NULL;
            }
        }
        struct sljit_jump *yes = sljit_emit_cmp(c, cond | SLJIT_32, SLJIT_R0, 0, SLJIT_IMM, imm);
        baseline_imm(c, sp - 16, JS_FALSE);
        struct sljit_jump *done = sljit_emit_jump(c, SLJIT_JUMP);
        sljit_set_label(yes, sljit_emit_label(c));
        baseline_imm(c, sp - 16, JS_TRUE);
        sljit_set_label(done, sljit_emit_label(c));
        struct sljit_jump *success = sljit_emit_jump(c, SLJIT_JUMP);
        sljit_set_label(slow, sljit_emit_label(c));
        return success;
    }

    switch (op) {
    case OP_add: case OP_sub: cond = -1; break;
    case OP_lt: cond = SLJIT_SIG_LESS; break;
    case OP_lte: cond = SLJIT_SIG_LESS_EQUAL; break;
    case OP_gt: cond = SLJIT_SIG_GREATER; break;
    case OP_gte: cond = SLJIT_SIG_GREATER_EQUAL; break;
    case OP_strict_eq: cond = SLJIT_EQUAL; break;
    case OP_strict_neq: cond = SLJIT_NOT_EQUAL; break;
    default: return NULL;
    }
    sljit_emit_op2(c, SLJIT_OR32, SLJIT_R0, 0, SLJIT_MEM1(BL_STACK), sp - 8,
                   SLJIT_MEM1(BL_STACK), sp - 24);
    struct sljit_jump *slow = sljit_emit_cmp(c, SLJIT_NOT_EQUAL | SLJIT_32,
                                            SLJIT_R0, 0, SLJIT_IMM, 0);
    struct sljit_jump *overflow = NULL;
    if (cond < 0) {
        int operation = op == OP_add ? SLJIT_ADD32 : SLJIT_SUB32;
        sljit_emit_op2(c, operation | SLJIT_SET_OVERFLOW, SLJIT_R0, 0,
                       SLJIT_MEM1(BL_STACK), sp - 32, SLJIT_MEM1(BL_STACK), sp - 16);
        overflow = sljit_emit_jump(c, SLJIT_OVERFLOW);
        sljit_emit_op1(c, SLJIT_MOV_U32, SLJIT_R0, 0, SLJIT_R0, 0);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(BL_STACK), sp - 32, SLJIT_R0, 0);
        /* Left operand already has the int tag. */
    } else {
        struct sljit_jump *yes = sljit_emit_cmp(c, cond | SLJIT_32, SLJIT_MEM1(BL_STACK), sp - 32,
                                              SLJIT_MEM1(BL_STACK), sp - 16);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM, 0);
        struct sljit_jump *joined = sljit_emit_jump(c, SLJIT_JUMP);
        sljit_set_label(yes, sljit_emit_label(c));
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM, 1);
        sljit_set_label(joined, sljit_emit_label(c));
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(BL_STACK), sp - 32, SLJIT_R0, 0);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(BL_STACK), sp - 24, SLJIT_IMM, JS_TAG_BOOL);
    }
    struct sljit_jump *done = sljit_emit_jump(c, SLJIT_JUMP);
    struct sljit_label *fallback = sljit_emit_label(c);
    sljit_set_label(slow, fallback);
    if (overflow)
        sljit_set_label(overflow, fallback);
    return done;
}

static void baseline_emit(struct sljit_compiler *c, JSFunctionBytecode *b,
                          int pc, int depth, int next_depth)
{
    const uint8_t *p = b->byte_code_buf + pc;
    int op = *p, next = pc + short_opcode_info(op).size;
    int dest = depth * (int)sizeof(JSValue);
    int slot = short_opcode_info(op).size == 2 ? p[1] :
               short_opcode_info(op).size == 3 ? get_u16(p + 1) : 0;
    if (op >= OP_push_minus1 && op <= OP_push_7) {
        baseline_imm(c, dest, js_int32(op - OP_push_0));
    } else if (op >= OP_get_loc0 && op <= OP_get_loc3) {
        baseline_copy(c, dest, BL_VARS, (op - OP_get_loc0) * 16, true);
    } else if (op >= OP_get_arg0 && op <= OP_get_arg3) {
        baseline_copy(c, dest, BL_ARGS, (op - OP_get_arg0) * 16, true);
    } else if ((op >= OP_get_var_ref0 && op <= OP_get_var_ref3) || op == OP_get_var_ref) {
        if (op != OP_get_var_ref)
            slot = op - OP_get_var_ref0;
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R2, 0, SLJIT_MEM1(SLJIT_S0), offsetof(BaselineFrame, sf));
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R2, 0, SLJIT_MEM1(SLJIT_R2), offsetof(JSStackFrame, cur_func));
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R2, 0, SLJIT_MEM1(SLJIT_R2), offsetof(JSObject, u.func.var_refs));
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R2, 0, SLJIT_MEM1(SLJIT_R2), slot * sizeof(JSVarRef *));
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R2, 0, SLJIT_MEM1(SLJIT_R2), offsetof(JSVarRef, pvalue));
        baseline_copy(c, dest, SLJIT_R2, 0, true);
    } else switch (op) {
    case OP_get_loc: case OP_get_loc8: case OP_get_loc_check:
        if (op == OP_get_loc_check) {
            struct sljit_jump *ok = sljit_emit_cmp(c, SLJIT_NOT_EQUAL | SLJIT_32,
                SLJIT_MEM1(BL_VARS), slot * 16 + 8, SLJIT_IMM, JS_TAG_UNINITIALIZED);
            baseline_leave(c, pc, depth, BL_CONTINUE);
            sljit_set_label(ok, sljit_emit_label(c));
        }
        baseline_copy(c, dest, BL_VARS, slot * 16, true);
        break;
    case OP_get_loc0_loc1:
        baseline_copy(c, dest, BL_VARS, 0, true);
        baseline_copy(c, dest + 16, BL_VARS, 16, true);
        break;
    case OP_get_arg:
        baseline_copy(c, dest, BL_ARGS, slot * 16, true);
        break;
    case OP_push_const: case OP_push_const8:
        if (op == OP_push_const)
            slot = get_u32(p + 1);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R2, 0, SLJIT_IMM, (sljit_sw)&b->cpool[slot]);
        baseline_copy(c, dest, SLJIT_R2, 0, true);
        break;
    case OP_push_i8: case OP_push_i16: case OP_push_i32:
        baseline_imm(c, dest, js_int32(op == OP_push_i8 ? (int8_t)p[1] :
                           op == OP_push_i16 ? (int16_t)slot : (int32_t)get_u32(p + 1)));
        break;
    case OP_null: case OP_undefined: case OP_push_false: case OP_push_true:
        baseline_imm(c, dest, op == OP_null ? JS_NULL : op == OP_undefined ?
                           JS_UNDEFINED : js_bool(op == OP_push_true));
        break;
    case OP_dup:
        baseline_copy(c, dest, BL_STACK, dest - 16, true);
        break;
    case OP_swap:
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R2, 0, SLJIT_MEM1(BL_STACK), dest - 16);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R3, 0, SLJIT_MEM1(BL_STACK), dest - 8);
        baseline_copy(c, dest - 16, BL_STACK, dest - 32, false);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(BL_STACK), dest - 32, SLJIT_R2, 0);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(BL_STACK), dest - 24, SLJIT_R3, 0);
        break;
    case OP_inc_loc: case OP_dec_loc: case OP_add_loc: {
        int where = p[1] * 16;
        int right = op == OP_add_loc ? SLJIT_MEM1(BL_STACK) : SLJIT_IMM;
        int right_arg = op == OP_add_loc ? dest - 16 : 1;
        sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R0, 0, SLJIT_MEM1(BL_VARS), where + 8);
        if (op == OP_add_loc)
            sljit_emit_op2(c, SLJIT_OR32, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_MEM1(BL_STACK), dest - 8);
        struct sljit_jump *mismatch = sljit_emit_cmp(c, SLJIT_NOT_EQUAL | SLJIT_32,
                                                     SLJIT_R0, 0, SLJIT_IMM, JS_TAG_INT);
        int operation = op == OP_dec_loc ? SLJIT_SUB32 : SLJIT_ADD32;
        sljit_emit_op2(c, operation | SLJIT_SET_OVERFLOW, SLJIT_R0, 0,
                       SLJIT_MEM1(BL_VARS), where, right, right_arg);
        struct sljit_jump *overflow = sljit_emit_jump(c, SLJIT_OVERFLOW);
        sljit_emit_op1(c, SLJIT_MOV_U32, SLJIT_R0, 0, SLJIT_R0, 0);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(BL_VARS), where, SLJIT_R0, 0);
        struct sljit_jump *done = sljit_emit_jump(c, SLJIT_JUMP);
        struct sljit_label *fallback = sljit_emit_label(c);
        sljit_set_label(mismatch, fallback);
        sljit_set_label(overflow, fallback);
        baseline_leave(c, pc, depth, BL_CONTINUE);
        sljit_set_label(done, sljit_emit_label(c));
        break;
    }
    case OP_nop:
        break;
    case OP_return:
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(BL_STACK), dest - 16);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R1, 0, SLJIT_MEM1(BL_STACK), dest - 8);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(SLJIT_S0), offsetof(BaselineFrame, ret), SLJIT_R0, 0);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(SLJIT_S0), offsetof(BaselineFrame, ret) + 8, SLJIT_R1, 0);
        /* fall through */
    case OP_return_undef:
        baseline_leave(c, next, next_depth, BL_RETURN);
        break;
    default: {
        struct sljit_jump *fast = baseline_primitive(c, op, dest);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_S0, 0);
        sljit_emit_op2(c, SLJIT_ADD, SLJIT_R1, 0, BL_STACK, 0, SLJIT_IMM, dest);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R2, 0, SLJIT_IMM, pc);
        sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS3(W, P, P, W),
                         SLJIT_IMM, SLJIT_FUNC_ADDR(baseline_runtime));
        struct sljit_jump *normal = sljit_emit_cmp(c, SLJIT_NOT_EQUAL, SLJIT_R0, 0, SLJIT_IMM, 1);
        int throw_depth = op == OP_put_field || op == OP_get_array_el ? next_depth : depth;
        baseline_leave(c, next, throw_depth, BL_THROW);
        sljit_set_label(normal, sljit_emit_label(c));
        if (op == OP_tail_call || op == OP_tail_call_method) {
            baseline_leave(c, next, depth, BL_RETURN);
        } else {
            struct sljit_jump *cont = sljit_emit_cmp(c, SLJIT_EQUAL, SLJIT_R0, 0, SLJIT_IMM, 0);
            baseline_leave(c, next, next_depth, BL_CONTINUE);
            struct sljit_label *done = sljit_emit_label(c);
            sljit_set_label(cont, done);
            if (fast)
                sljit_set_label(fast, done);
        }
        break;
    }
    }
}

static bool baseline_terminal(int op)
{
    return op == OP_return || op == OP_return_undef ||
           op == OP_tail_call || op == OP_tail_call_method;
}

enum { BL_REACHABLE = 1, BL_ENTRY = 2 };

typedef struct {
    uint16_t end, last;
    uint8_t flags;
} BaselineBlock;

typedef struct {
    struct sljit_jump *jump;
    uint16_t target;
} BaselineLink;

typedef struct {
    uint8_t target[BASELINE_LIMIT];
    BaselineBlock block[BASELINE_LIMIT];
    struct sljit_label *entry[BASELINE_LIMIT], *body[BASELINE_LIMIT];
    uint16_t queue[BASELINE_LIMIT];
    BaselineLink link[BASELINE_LIMIT * 2];
    int queued, links;
} BaselineCompiler;

static void baseline_visit(BaselineCompiler *work, int pc)
{
    BaselineBlock *b = &work->block[pc];
    if (!(b->flags & BL_REACHABLE) && b->end) {
        b->flags |= BL_REACHABLE;
        work->queue[work->queued++] = pc;
    }
}

/* Build straight-line runs at every regular branch target. The shorter
   runs can be reached from native code without charging another entry. */
static bool baseline_plan(BaselineCompiler *work, const uint8_t *bc, int end)
{
    for (int pc = 0; pc < end;) {
        int op = bc[pc];
        if (op >= OP_COUNT)
            return false;
        int size = short_opcode_info(op).size;
        if (!size || size > end - pc)
            return false;
        if (jit_is_branch(op)) {
            int64_t target = jit_target(bc, pc);
            if (target < 0 || target >= end)
                return false;
            work->target[target] = 1;
        }
        pc += size;
    }
    for (int first = 0; first < end;) {
        int pc = first, count = 0, last = first;
        while (pc < end && (pc == first || !work->target[pc])) {
            int op = bc[pc];
            if (!jit_baseline_opcode(op))
                break;
            count++;
            last = pc;
            pc += short_opcode_info(op).size;
            if (jit_is_branch(op) || baseline_terminal(op))
                break;
        }
        if (count) {
            BaselineBlock *b = &work->block[first];
            b->end = pc;
            b->last = last;
            if (count >= 4 || (count >= 2 && baseline_terminal(bc[last]))) {
                b->flags |= BL_ENTRY;
                baseline_visit(work, first);
            }
            first = pc;
        } else {
            first += short_opcode_info(bc[first]).size;
        }
    }
    /* Include a short prologue if it can reach a selected block before
       interpreting another opcode. */
    BaselineBlock *entry = &work->block[0];
    if (entry->end && !(entry->flags & BL_ENTRY)) {
        int op = bc[entry->last];
        bool joins = !baseline_terminal(op) && entry->end < end &&
                     (!jit_is_branch(op) || short_opcode_info(op).n_pop) &&
                     (work->block[entry->end].flags & BL_ENTRY);
        if (jit_is_branch(op))
            joins |= (work->block[jit_target(bc, entry->last)].flags & BL_ENTRY) != 0;
        if (joins) {
            entry->flags |= BL_ENTRY;
            baseline_visit(work, 0);
        }
    }
    for (int i = 0; i < work->queued; i++) {
        const BaselineBlock *b = &work->block[work->queue[i]];
        int op = bc[b->last];
        if (jit_is_branch(op)) {
            baseline_visit(work, (int)jit_target(bc, b->last));
        }
        if (!baseline_terminal(op) && b->end < end &&
            (!jit_is_branch(op) || short_opcode_info(op).n_pop)) {
            baseline_visit(work, b->end);
        }
    }
    return work->queued != 0;
}

static void baseline_edge(struct sljit_compiler *c, BaselineCompiler *work, int target, int depth)
{
    if (target >= BASELINE_LIMIT || !(work->block[target].flags & BL_REACHABLE)) {
        baseline_leave(c, target, depth, BL_CONTINUE);
        return;
    }
    if (depth)
        sljit_emit_op2(c, SLJIT_ADD, BL_STACK, 0, BL_STACK, 0, SLJIT_IMM, depth * 16);
    assert(work->links < countof(work->link));
    work->link[work->links++] = (BaselineLink){sljit_emit_jump(c, SLJIT_JUMP), target};
}

/* A backward edge at an empty stack belongs to the VM's OSR policy
   until that exact loop has been rejected. No poll or value is consumed
   on a miss. The VM observes and executes the original opcode once. */
static sljit_sw SLJIT_FUNC baseline_can_loop(BaselineFrame *f, JSValue *sp, sljit_sw pc)
{
    if (sp != f->stack_base || f->b->var_ref_count)
        return true;
    int end = pc + short_opcode_info(f->b->byte_code_buf[pc]).size;
    int header = (int)jit_target(f->b->byte_code_buf, pc);
    for (JITSite *site = f->b->jit_loops; site; site = site->next) {
        if (site->header == header && site->end == end)
            return site->rejected;
    }
    return false;
}

static void baseline_branch_edge(struct sljit_compiler *c, BaselineCompiler *work,
                                  int pc, int target, int depth, int next_depth)
{
    if (target <= pc) {
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_S0, 0);
        sljit_emit_op2(c, SLJIT_ADD, SLJIT_R1, 0, BL_STACK, 0, SLJIT_IMM, next_depth * 16);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R2, 0, SLJIT_IMM, pc);
        sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS3(W, P, P, W),
                         SLJIT_IMM, SLJIT_FUNC_ADDR(baseline_can_loop));
        struct sljit_jump *allowed = sljit_emit_cmp(c, SLJIT_NOT_EQUAL,
                                                    SLJIT_R0, 0, SLJIT_IMM, 0);
        baseline_leave(c, pc, depth, BL_CONTINUE);
        sljit_set_label(allowed, sljit_emit_label(c));
    }
    sljit_emit_op1(c, SLJIT_MOV, SLJIT_R2, 0, SLJIT_MEM1(SLJIT_S0), offsetof(BaselineFrame, ctx));
    int budget = offsetof(JSContext, interrupt_counter);
    struct sljit_jump *budget_ok = sljit_emit_cmp(c, SLJIT_SIG_GREATER | SLJIT_32,
                                                 SLJIT_MEM1(SLJIT_R2), budget, SLJIT_IMM, 1);
    baseline_leave(c, pc, depth, BL_CONTINUE);
    sljit_set_label(budget_ok, sljit_emit_label(c));
    sljit_emit_op2(c, SLJIT_SUB32, SLJIT_MEM1(SLJIT_R2), budget, SLJIT_MEM1(SLJIT_R2), budget,
                   SLJIT_IMM, 1);
    baseline_edge(c, work, target, next_depth);
}

static void baseline_emit_branch(struct sljit_compiler *c, BaselineCompiler *work,
                                  const uint8_t *bc, int pc, int depth)
{
    int op = bc[pc], target = (int)jit_target(bc, pc);
    const JSOpCode *info = &short_opcode_info(op);
    if (!info->n_pop) {
        baseline_branch_edge(c, work, pc, target, depth, depth);
        return;
    }
    /* Immediate truthiness uses the same test as the interpreter. Other
       tags return before the branch so the VM can consume their value. */
    int offset = (depth - 1) * 16;
    struct sljit_jump *simple = sljit_emit_cmp(c, SLJIT_LESS_EQUAL | SLJIT_32,
                                              SLJIT_MEM1(BL_STACK), offset + 8,
                                              SLJIT_IMM, JS_TAG_UNDEFINED);
    baseline_leave(c, pc, depth, BL_CONTINUE);
    sljit_set_label(simple, sljit_emit_label(c));
    int cond = op == OP_if_true || op == OP_if_true8 ? SLJIT_NOT_EQUAL : SLJIT_EQUAL;
    struct sljit_jump *taken = sljit_emit_cmp(c, cond | SLJIT_32,
                                            SLJIT_MEM1(BL_STACK), offset, SLJIT_IMM, 0);
    baseline_branch_edge(c, work, pc, pc + info->size, depth, depth - 1);
    sljit_set_label(taken, sljit_emit_label(c));
    baseline_branch_edge(c, work, pc, target, depth, depth - 1);
}

static no_inline JITCode *baseline_compile(JSRuntime *rt, JSFunctionBytecode *b)
{
    const uint8_t *bc = b->byte_code_buf;
    int end = b->byte_code_len;
    if (end <= 0 || end > BASELINE_LIMIT || b->stack_size > INT16_MAX ||
        js_check_stack_overflow(rt, 16384))
        return NULL;
    BaselineCompiler *work = js_mallocz_rt(rt, sizeof(*work));
    struct sljit_compiler *c = NULL;
    JITCode *code = NULL;
    JITAllocation allocation = {rt, 0};
    if (!work || !baseline_plan(work, bc, end))
        goto done;
    c = sljit_create_compiler(rt);
    if (!c)
        goto done;

    for (int first = 0; first < end; first++) {
        const BaselineBlock *block = &work->block[first];
        if (!(block->flags & BL_REACHABLE))
            continue;
        if (block->flags & BL_ENTRY) {
            work->entry[first] = sljit_emit_label(c);
            sljit_emit_enter(c, 0, SLJIT_ARGS2(W, P, P), 4, 4, 0);
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_S0), offsetof(BaselineFrame, sf));
            sljit_emit_op1(c, SLJIT_MOV, BL_VARS, 0, SLJIT_MEM1(SLJIT_R0), offsetof(JSStackFrame, var_buf));
            sljit_emit_op1(c, SLJIT_MOV, BL_ARGS, 0, SLJIT_MEM1(SLJIT_R0), offsetof(JSStackFrame, arg_buf));
        } else {
            /* SLJIT tracks the current register context for returns in
               blocks reached only by jumps. */
            sljit_set_context(c, 0, SLJIT_ARGS2(W, P, P), 4, 4, 0);
        }
        work->body[first] = sljit_emit_label(c);
        int depth = 0;
        for (int at = first; at < block->end;) {
            int op = bc[at];
            if (jit_is_branch(op)) {
                baseline_emit_branch(c, work, bc, at, depth);
                break;
            }
            const JSOpCode *info = &short_opcode_info(op);
            int next = depth + info->n_push - info->n_pop;
            if (op == OP_call || op == OP_call_method)
                next -= get_u16(bc + at + 1);
            else if (op >= OP_call0 && op <= OP_call3)
                next -= op - OP_call0;
            baseline_emit(c, b, at, depth, next);
            depth = next;
            at += info->size;
        }
        if (!baseline_terminal(bc[block->last]) && !jit_is_branch(bc[block->last]))
            baseline_edge(c, work, block->end, depth);
    }

    if (sljit_get_compiler_error(c))
        goto done;
    for (int i = 0; i < work->links; i++)
        sljit_set_label(work->link[i].jump, work->body[work->link[i].target]);
    code = js_mallocz_rt(rt, sizeof(*code) + 2 * end * sizeof(uint16_t));
    if (!code)
        goto done;
    code->entry = sljit_generate_code(c, 0, &allocation);
    if (!code->entry) {
        js_free_rt(rt, code);
        code = NULL;
        goto done;
    }
    code->bytes = sljit_get_generated_code_size(c);
    code->mapped = allocation.bytes;
    uint16_t *table = (uint16_t *)code->exits;
    for (int i = 0; i < end; i++) {
        if (work->entry[i]) {
            uintptr_t offset = sljit_get_label_addr(work->entry[i]) - (uintptr_t)code->entry;
            if (offset >= UINT16_MAX) {
                jit_release_code(rt, code);
                code = NULL;
                goto done;
            }
            table[i] = offset + 1;
        }
    }

done:
    if (c)
        sljit_free_compiler(c);
    js_free_rt(rt, work);
    return code;
}

static no_inline JITSite *jit_baseline_prepare(JSRuntime *rt, JSFunctionBytecode *b)
{
    JITSite *site = b->jit_baseline;
    if (b->byte_code_len > BASELINE_LIMIT || b->jit_calls < rt->jit_threshold ||
        baseline_stopped(rt))
        return NULL;
    if (site) {
        if (site->busy || site->rejected)
            return NULL;
        if (site->code)
            return site;
        if (site->cooldown) {
            site->cooldown--;
            return NULL;
        }
    }
    if (!rt->jit_compile_budget || !rt->jit_cache_limit)
        return NULL;
    if (!site) {
        site = js_mallocz_rt(rt, sizeof(*site));
        if (!site)
            return NULL;
        b->jit_baseline = site;
    }
    if (rt->jit_compile_budget != UINT32_MAX)
        rt->jit_compile_budget--;
    uint64_t start = jit_now();
    site->busy = true;
    JITCode *code = baseline_compile(rt, b);
    site->busy = false;
    rt->jit_stats.compile_ns += jit_now() - start;
    if (!code) {
        site->rejected = true;
        return NULL;
    }
    site->code = code;
    site->baseline_offsets = (const uint16_t *)code->exits;
    jit_touch_site(rt, site);
    rt->jit_stats.baseline_compiled++;
    rt->jit_stats.baseline_bytes += code->bytes;
    rt->jit_stats.active_code_bytes += code->bytes;
    if (rt->jit_stats.active_code_bytes > rt->jit_stats.peak_code_bytes)
        rt->jit_stats.peak_code_bytes = rt->jit_stats.active_code_bytes;
    return site;
}

static no_inline BaselineResume jit_baseline_run(JSContext *ctx, JSFunctionBytecode *b,
        JSStackFrame *sf, JSValueConst receiver, JSValue *sp, JITSite *site, int pc, unsigned offset)
{
    JSRuntime *rt = ctx->rt;
    if (site->busy || baseline_stopped(rt) || js_check_stack_overflow(rt, 4096))
        return (BaselineResume){pc, 0, false, false, JS_UNDEFINED};
    JITCode *code = site->code;
    BaselineFrame frame = {ctx, b, sf, receiver, JS_UNDEFINED,
                           (uint16_t *)code->exits + b->byte_code_len,
                           sf->var_buf + b->var_count, sp};
    BaselineEntry entry;
    uintptr_t addr = (uintptr_t)code->entry + offset - 1;
    _Static_assert(sizeof(entry) == sizeof(addr), "unexpected code address size");
    memcpy(&entry, &addr, sizeof(entry));
    site->busy = true;
    jit_touch_site(rt, site);
    rt->jit_stats.baseline_entries++;
    int result = entry(&frame, sp);
    site->busy = false;
    if (rt->jit_mapped > rt->jit_cache_limit)
        jit_make_room(rt, 0);
    unsigned action = (unsigned)result >> 28;
    return (BaselineResume){(result >> 16) & 0xfff, frame.exit_base - sp + (int16_t)result,
                            action == BL_THROW, action == BL_RETURN, frame.ret};
}

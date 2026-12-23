static void jit_math_bits(struct sljit_compiler *c, int reg, JITOperand src)
{
    if (SLJIT_IS_REG(src.op))
        sljit_emit_fcopy(c, SLJIT_COPY_FROM_F64, src.op, reg);
    else
        sljit_emit_op1(c, SLJIT_MOV, reg, 0, src.op, src.arg);
}

/* Match js_math_min_max, including first-NaN propagation and both signs
   of zero. Equal nonzero operands have identical bit representations. */
static void jit_math_min_max(JITEmitter *e, bool max, JITOperand dst,
                             JITOperand a, JITOperand b)
{
    struct sljit_compiler *c = e->c;
    struct sljit_jump *left, *same, *nan, *done_left, *done_right;
    struct sljit_label *label;

    left = sljit_emit_fcmp(c, max ? SLJIT_ORDERED_GREATER : SLJIT_ORDERED_LESS,
                           a.op, a.arg, b.op, b.arg);
    same = sljit_emit_fcmp(c, SLJIT_ORDERED_EQUAL, a.op, a.arg, b.op, b.arg);
    nan = sljit_emit_fcmp(c, SLJIT_UNORDERED, a.op, a.arg, a.op, a.arg);
    jit_move(e, dst, b);
    done_right = sljit_emit_jump(c, SLJIT_JUMP);

    label = sljit_emit_label(c);
    sljit_set_label(left, label);
    sljit_set_label(nan, label);
    jit_move(e, dst, a);
    done_left = sljit_emit_jump(c, SLJIT_JUMP);

    sljit_set_label(same, sljit_emit_label(c));
    jit_math_bits(c, SLJIT_R0, a);
    jit_math_bits(c, SLJIT_R3, b);
    sljit_emit_op2(c, max ? SLJIT_AND : SLJIT_OR, SLJIT_R0, 0,
                   SLJIT_R0, 0, SLJIT_R3, 0);
    if (SLJIT_IS_REG(dst.op))
        sljit_emit_fcopy(c, SLJIT_COPY_TO_F64, dst.op, SLJIT_R0);
    else
        sljit_emit_op1(c, SLJIT_MOV, dst.op, dst.arg, SLJIT_R0, 0);
    label = sljit_emit_label(c);
    sljit_set_label(done_left, label);
    sljit_set_label(done_right, label);
}

static void jit_emit_math(JITEmitter *e, int id)
{
    struct sljit_compiler *c = e->c;
    JITValue *v = &e->g->values[id];
    JITOperand dst = jit_operand(e, id);
    int offset = offsetof(JITFrame, intrinsic_calls);
    bool max = v->imm == JIT_MATH_MAX;

    /* JS_CallInternal polls once before dispatching to js_call_c_function. */
    if (v->exit_id >= 0)
        jit_emit_poll(e, v->exit_id);
    if (v->type == JIT_I32) {
        JITOperand a = jit_operand(e, v->lhs);
        JITOperand b = jit_operand(e, v->rhs);
        int cond = max ? SLJIT_SIG_GREATER : SLJIT_SIG_LESS;
        int reg = SLJIT_IS_REG(dst.op) ? dst.op : SLJIT_R0;
        jit_move(e, (JITOperand){ reg, 0, false }, b);
        sljit_emit_select(c, cond | SLJIT_32 | SLJIT_COMPARE_SELECT, reg, a.op, a.arg, reg);
        if (SLJIT_IS_MEM(dst.op))
            jit_move(e, dst, (JITOperand){ reg, 0, false });
    } else {
        JITOperand a = jit_as_float(e, v->lhs, SLJIT_FR0);
        if (v->imm == JIT_MATH_ABS) {
            sljit_emit_fop1(c, SLJIT_ABS_F64, dst.op, dst.arg, a.op, a.arg);
        } else {
            JITOperand b = jit_as_float(e, v->rhs, SLJIT_FR1);
            jit_math_min_max(e, max, dst, a, b);
        }
    }
    if (v->exit_id < 0)
        return; // an internal integer min/max, no JS call
    sljit_emit_op2(c, SLJIT_ADD32, SLJIT_MEM1(SLJIT_S0), offset,
                   SLJIT_MEM1(SLJIT_S0), offset, SLJIT_IMM, 1);
}

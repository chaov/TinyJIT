/* A child borrows the caller's field table for object parameters. Numeric
   slots, the countdown and the result are private to this call.
   All failures resume the caller's VM snapshot. */
enum {
    JIT_CHILD_RETURN = -1,
    JIT_CHILD_POLL = -2,
    JIT_CHILD_SIZE = offsetof(JITFrame, slots) + (JIT_MAX_SLOTS + 1) * sizeof(JITSlot),
};

static int jit_child_base(const JITEmitter *e)
{
    return (e->spills + JIT_TEMPS) * sizeof(JITSlot);
}

static int jit_local_size(const JITEmitter *e)
{
    int size = jit_child_base(e);
    if (e->g->direct_count)
        size += JIT_CHILD_SIZE;
    if (e->g->direct_count || e->g->callback_count)
        size += (2 + e->registers + e->fregisters) * sizeof(JITSlot);
    return size;
}

/* Save the budget, iteration count and all allocated scratch registers,
   including pinned FP constants. SLJIT preserves S0 and any other ABI-saved
   registers in the child's prologue/epilogue. R0 holds the return status. */
static void jit_call_registers(JITEmitter *e, bool restore)
{
    int offset = jit_child_base(e) + (e->g->direct_count ? JIT_CHILD_SIZE : 0);
    int i;
    for (i = 1; i < e->registers + 4 && SLJIT_R(i) < SLJIT_FIRST_SAVED_REG; i++) {
        if (i == 3)
            continue; // R3 is temporary
        JITOperand reg = { SLJIT_R(i), 0, false };
        JITOperand mem = { SLJIT_MEM1(SLJIT_SP), offset, false };
        jit_move(e, restore ? reg : mem, restore ? mem : reg);
        offset += sizeof(JITSlot);
    }
    for (i = 2; i < e->fregisters + 2 && SLJIT_FR(i) < SLJIT_FIRST_SAVED_FLOAT_REG; i++) {
        JITOperand reg = { SLJIT_FR(i), 0, true };
        JITOperand mem = { SLJIT_MEM1(SLJIT_SP), offset, true };
        jit_move(e, restore ? reg : mem, restore ? mem : reg);
        offset += sizeof(JITSlot);
    }
    assert(offset <= jit_local_size(e));
}

static sljit_sw SLJIT_FUNC jit_callback(JITFrame *frame, sljit_sw index);

static void jit_emit_callback(JITEmitter *e, int id)
{
    JITValue *v = &e->g->values[id];
    struct sljit_compiler *c = e->c;
    int index = v->exit_id;
    int result = e->g->slot_count + e->g->exits[index].info.depth - v->imm - 1;
    jit_spill_state(e, index);
    jit_call_registers(e, false);
    sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_S0, 0);
    sljit_emit_op1(c, SLJIT_MOV, SLJIT_R1, 0, SLJIT_IMM, index);
    sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS2(W, P, W), SLJIT_IMM, SLJIT_FUNC_ADDR(jit_callback));
    struct sljit_jump *ok = sljit_emit_cmp(c, SLJIT_EQUAL, SLJIT_RETURN_REG, 0, SLJIT_IMM, 0);
    /* The helper already owns a complete post-call VM state. Never
       spill over the result or restart at the call instruction. */
    sljit_emit_return(c, SLJIT_MOV, SLJIT_IMM, index);
    sljit_set_label(ok, sljit_emit_label(c));
    jit_call_registers(e, true);
    sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R1, 0, SLJIT_MEM1(SLJIT_S0), offsetof(JITFrame, budget));
    if (v->type != JIT_UNDEF)
        jit_move(e, jit_operand(e, id), jit_frame_slot(result, true));
}

static void jit_emit_direct(JITEmitter *e, int id)
{
    JITValue *v = &e->g->values[id];
    const JITCall *call = &e->g->calls[v->imm];
    const JITCode *child = call->child;
    struct sljit_compiler *c = e->c;
    int base = jit_child_base(e);
    int budget = base + offsetof(JITFrame, budget);
    int slots = base + offsetof(JITFrame, slots);
    int i;

    /* A failed, side-effect-free child is retried by the interpreter at
       the call opcode. Keep the original countdown until it succeeds. */
    jit_call_registers(e, false);
    jit_emit_poll(e, v->exit_id);
    sljit_emit_op1(c, SLJIT_MOV32, SLJIT_MEM1(SLJIT_SP), budget, SLJIT_R1, 0);
    if (call->flags & (JIT_OBJECT_CALL | JIT_METHOD_CALL))
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(SLJIT_SP),
                       base + offsetof(JITFrame, caller), SLJIT_S0, 0);
    for (i = 0; i < child->slot_count; i++) {
        int arg = child->slot[i] - JIT_ARG;
        if (child->input[i] == JIT_UNDEF || child->input[i] == JIT_REF)
            continue;
        if (arg < 0 || arg >= call->argc || !jit_numeric(child->input[i])) {
            e->failed = true;
            return;
        }
        JITOperand dst = { SLJIT_MEM1(SLJIT_SP), slots + i * sizeof(JITSlot),
                           child->input[i] == JIT_F64 };
        jit_move(e, dst, jit_operand(e, call->args[arg]));
    }

    sljit_get_local_base(c, SLJIT_R0, 0, base);
    sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS1(W, P), SLJIT_IMM, SLJIT_FUNC_ADDR(child->entry));
    jit_call_registers(e, true);
    /* A child poll must allow OSR again after the interpreter polls. */
    jit_patch(e, sljit_emit_cmp(c, SLJIT_EQUAL, SLJIT_RETURN_REG, 0,
              SLJIT_IMM, JIT_CHILD_POLL), ~v->exit_id);
    jit_patch(e, sljit_emit_cmp(c, SLJIT_NOT_EQUAL, SLJIT_RETURN_REG, 0,
              SLJIT_IMM, JIT_CHILD_RETURN), ~call->fail_exit);
    sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R1, 0, SLJIT_MEM1(SLJIT_SP), budget);
    jit_move(e, jit_operand(e, id), (JITOperand){ SLJIT_MEM1(SLJIT_SP),
             slots + child->slot_count * sizeof(JITSlot), v->type == JIT_F64 });
    jit_count_call(e, true, call->numeric, call->flags);
}

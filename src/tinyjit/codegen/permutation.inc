/* A permutation of existing dense slots can transfer JSValue ownership
   without changing refcounts. Prove it from SSA uses, independently of
   the source's variable names, stack shuffles and operation ordering. */
static bool jit_emit_permutation(JITEmitter *e)
{
    enum { MAX_MOVES = 8, STRIDE = sizeof(sljit_sw) + sizeof(JSValue) };
    const JITGraph *g = e->g;
    const JITBlock *block = &g->blocks[0];
    struct sljit_compiler *c = e->c;
    int reads[MAX_MOVES], source[MAX_MOVES];
    int i, j, n = 0, used = 0, written = 0, slot = -1;
    int base = e->spills * sizeof(JITSlot);
    int sp = SLJIT_MEM1(SLJIT_SP), ptr = SLJIT_MEM1(SLJIT_R0);
    _Static_assert(MAX_MOVES * STRIDE <= JIT_TEMPS * sizeof(JITSlot),
                   "permutation exceeds parallel move scratch space");
    _Static_assert(sizeof(JSValue) == 2 * sizeof(sljit_sw), "unexpected JSValue size");

    if (!g->function || g->child || g->block_count != 1 || !g->has_array ||
        block->poll >= 0 || block->successors != 1 || block->target[0] >= 0 ||
        g->exits[~block->target[0]].info.kind != JIT_RETURN || block->out.depth)
        return false;

    /* Each source must be read before its slot is overwritten. Each
       read feeds exactly one store, each destination is written once,
       and no value escapes via a return, call, branch or computation. */
    for (i = block->first; i < block->limit; i++) {
        const JITValue *v = &g->values[i];
        if (v->op == JIT_PHI || (v->op == JIT_CONST && v->type == JIT_I32))
            continue;
        if (v->op != OP_get_array_el && v->op != OP_get_array_el2 &&
            v->op != OP_put_array_el)
            return false;
        if (slot < 0)
            slot = v->imm;
        if (slot != v->imm || slot >= g->slot_count ||
            g->receivers.classes[slot] != JS_CLASS_ARRAY)
            return false;
        for (j = 0; j < n; j++)
            if (jit_same_index(g, v->lhs, g->values[reads[j]].lhs))
                break;
        if (v->op == OP_put_array_el) {
            int k;
            for (k = 0; k < n && reads[k] != v->rhs; k++)
                ;
            if (j == n || k == n || (written & (1 << j)) || (used & (1 << k)))
                return false;
            written |= 1 << j;
            used |= 1 << k;
            source[j] = k;
        } else {
            if (j != n || n == MAX_MOVES)
                return false;
            reads[n++] = i;
        }
    }
    if (n < 2 || used != (1 << n) - 1 || written != used)
        return false;

    /* No mutation is visible before all checks pass. A hole, invalid
       index or dynamic alias can therefore resume at the first load.
       A two-slot swap on identical indices is always a no-op. */
    int miss = ~g->values[reads[0]].exit_id;
    for (i = 0; i < n; i++) {
        JITOperand index = jit_operand(e, g->values[reads[i]].lhs);
        int offset = base + i * STRIDE;
        sljit_emit_op1(c, SLJIT_MOV_U32, SLJIT_R0, 0, index.op, index.arg);
        jit_patch(e, sljit_emit_cmp(c, SLJIT_GREATER_EQUAL | SLJIT_32, SLJIT_R0, 0,
                  SLJIT_MEM1(SLJIT_S0), offsetof(JITFrame, count) + slot * sizeof(uint32_t)),
                  miss);
        if (n > 2) {
            for (j = 0; j < i; j++) {
                JITOperand prev = jit_operand(e, g->values[reads[j]].lhs);
                jit_patch(e, sljit_emit_cmp(c, SLJIT_EQUAL | SLJIT_32, SLJIT_R0, 0,
                          prev.op, prev.arg), miss);
            }
        }
        sljit_emit_op2(c, SLJIT_SHL, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, 4);
        sljit_emit_op2(c, SLJIT_ADD, SLJIT_R0, 0, SLJIT_R0, 0,
                       SLJIT_MEM1(SLJIT_S0), jit_frame_slot(slot, false).arg);
        sljit_emit_op1(c, SLJIT_MOV, sp, offset, SLJIT_R0, 0);
        for (j = 0; j < (int)sizeof(JSValue); j += sizeof(sljit_sw))
            sljit_emit_op1(c, SLJIT_MOV, sp, offset + sizeof(sljit_sw) + j, ptr, j);
    }
    for (i = 0; i < n; i++) {
        int offset = base + source[i] * STRIDE + sizeof(sljit_sw);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, sp, base + i * STRIDE);
        for (j = 0; j < (int)sizeof(JSValue); j += sizeof(sljit_sw))
            sljit_emit_op1(c, SLJIT_MOV, ptr, j, sp, offset + j);
    }
    return true;
}

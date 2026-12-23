/* SLJIT lowering for the typed SSA graph. R0 and R3 are temporaries, R1 holds the
   interrupt countdown, R2 counts completed backedges and S0 points at the
   unboxed OSR frame. The native function makes no calls into the VM. */
enum {
    JIT_REGS = SLJIT_NUMBER_OF_REGISTERS - 5,
    JIT_FREGS = SLJIT_NUMBER_OF_FLOAT_REGISTERS - 2,
    JIT_SPILL_BASE = JIT_REGS + JIT_FREGS,
    JIT_TEMPS = JIT_MAX_SLOTS + JIT_MAX_STACK,
    JIT_SPILLS = 2 * JIT_TEMPS + 4,
    JIT_PATCHES = 2 * (JIT_MAX_BLOCKS + JIT_MAX_EXITS),
};

typedef struct {
    sljit_s32 op;
    sljit_sw arg;
    bool fp;
} JITOperand;

typedef struct {
    struct sljit_compiler *c;
    JITGraph *g;
    struct sljit_label *blocks[JIT_MAX_BLOCKS], *exits[JIT_MAX_EXITS];
    struct sljit_jump *patch[JIT_PATCHES];
    int destination[JIT_PATCHES];
    uint8_t literal_reg[JIT_MAX_VALUES + 1];
    uint16_t invariant[JIT_METHOD_BASE + JIT_MAX_FIELDS]; // pinned SSA id, or 0
    int last_access[JIT_METHOD_BASE];
    bool live_exit[JIT_MAX_EXITS];
    int count, spills, registers, fregisters;
    bool failed;
} JITEmitter;

/* Single-pass linear scan. A use includes any exit snapshot that can
   materialize the value. GP and FP registers share an 8-byte spill area.
   Integer constants are immediates. Arrays live in the OSR frame. */
static bool jit_allocate(JITEmitter *e)
{
    int last[JIT_SPILL_BASE + JIT_SPILLS] = {0};
    int i, loc, limit;
    for (i = 1; i <= e->g->value_count; i++) {
        JITValue *v = &e->g->values[i];
        if ((v->op == JIT_CONST && v->type != JIT_F64) || v->type == JIT_UNDEF ||
            v->type == JIT_REF || v->op == OP_put_array_el || v->op == OP_put_field)
            continue;
        /* Coalesce a dying register with its non-throwing consumer. A
           checked operation still needs its inputs for the miss snapshot.
           A header register stays reserved across the backedge, but the
           current SSA value may die earlier. Keep that reservation when
           updating its last consumer in place. */
        if (v->exit_id < 0 && v->lhs &&
            (v->type == JIT_BOOL || v->op == OP_add || v->op == OP_sub ||
             v->op == OP_mul || v->op == OP_div || v->op == OP_neg ||
             v->op == OP_and || v->op == OP_or || v->op == OP_xor ||
             v->op == OP_shl || v->op == OP_sar)) {
            JITValue *input = &e->g->values[v->lhs];
            if (input->last_use == i && input->op != JIT_CONST &&
                input->location < JIT_SPILL_BASE &&
                jit_numeric(input->type) &&
                (input->type == JIT_F64) == (v->type == JIT_F64)) {
                v->location = input->location;
                last[v->location] = max_int(last[v->location], v->last_use);
                continue;
            }
        }
        loc = v->type == JIT_F64 ? JIT_REGS : 0;
        limit = v->type == JIT_F64 ? JIT_SPILL_BASE : JIT_REGS;
        while (loc < limit && last[loc] >= i)
            loc++;
        if (loc == limit)
            loc = JIT_SPILL_BASE;
        for (; loc < JIT_SPILL_BASE + JIT_SPILLS && last[loc] >= i; loc++)
            ;
        if (loc == JIT_SPILL_BASE + JIT_SPILLS)
            return false;
        v->location = loc;
        /* Only cyclic regions can re-enter the header. In acyclic code
           even entry phis can expire after their last live snapshot. */
        last[loc] = e->g->backedge_count && i <= e->g->slot_count
            ? e->g->value_count + 1 : v->last_use;
        if (loc < JIT_REGS)
            e->registers = max_int(e->registers, loc + 1);
        else if (loc < JIT_SPILL_BASE)
            e->fregisters = max_int(e->fregisters, loc - JIT_REGS + 1);
        else
            e->spills = max_int(e->spills, loc - JIT_SPILL_BASE + 1);
    }
    return true;
}

static JITOperand jit_operand(JITEmitter *e, int id)
{
    JITValue *v = &e->g->values[id];
    if (v->op == JIT_CONST && v->type != JIT_F64)
        return (JITOperand){ SLJIT_IMM, v->imm, false };
    if (v->location < JIT_REGS)
        return (JITOperand){ SLJIT_R(4 + v->location), 0, false };
    if (v->location < JIT_SPILL_BASE)
        return (JITOperand){ SLJIT_FR(2 + v->location - JIT_REGS), 0, true };
    return (JITOperand){ SLJIT_MEM1(SLJIT_SP), (v->location - JIT_SPILL_BASE) * 8,
                         v->type == JIT_F64 };
}

static JITOperand jit_frame_slot(int i, bool fp)
{
    return (JITOperand){ SLJIT_MEM1(SLJIT_S0),
                         offsetof(JITFrame, slots) + i * sizeof(JITSlot), fp };
}

static void jit_move(JITEmitter *e, JITOperand dst, JITOperand src)
{
    if (dst.fp) {
        sljit_emit_fop1(e->c, src.fp ? SLJIT_MOV_F64 : SLJIT_CONV_F64_FROM_S32,
                        dst.op, dst.arg, src.op, src.arg);
    } else {
        assert(!src.fp);
        sljit_emit_op1(e->c, SLJIT_MOV32, dst.op, dst.arg, src.op, src.arg);
    }
}

static bool jit_overlap(JITOperand a, JITOperand b)
{
    return a.op == b.op && a.arg == b.arg && (a.fp == b.fp || SLJIT_IS_MEM(a.op));
}

static void jit_patch(JITEmitter *e, struct sljit_jump *jump, int dest)
{
    if (!jump || e->count == JIT_PATCHES) {
        e->failed = true;
        return;
    }
    if (dest < 0)
        e->live_exit[~dest] = true;
    e->patch[e->count] = jump;
    e->destination[e->count++] = dest;
}

static bool jit_backward_exit(const JITGraph *g, int dest)
{
    const JITExit *exit = &g->exits[~dest].info;
    return exit->kind == JIT_LEAVE && exit->pc < g->header;
}

/* Phi operands are parallel assignments. Save sources threatened by an
   earlier move before changing any destination (including cycles). */
static void jit_emit_edge(JITEmitter *e, JITBlock *from, int dest, bool final)
{
    JITGraph *g = e->g;
    struct sljit_compiler *c = e->c;
    if (dest >= 0) {
        JITBlock *to = &g->blocks[dest];
        JITOperand src[JIT_TEMPS], dst[JIT_TEMPS];
        int i, j, n = 0;
        for (i = to->first; i < to->limit && g->values[i].op == JIT_PHI; i++) {
            int slot = g->values[i].imm;
            int input = from->out.ids[slot];
            if (dest == 0 && (to->dead & (UINT64_C(1) << slot)))
                continue;
            if (dest == 0 && (g->carried_int & (UINT64_C(1) << slot))) {
                /* The local is dead in native code until its definition.
                   Preserve it for a poll or other exit before that point. */
                jit_move(e, jit_frame_slot(slot, false), jit_operand(e, input));
                continue;
            }
            if (input == i || g->values[i].type == JIT_UNDEF)
                continue;
            if (g->values[i].type == JIT_REF) {
                int ref = g->values[input].imm;
                size_t offset = g->values[input].op != JIT_ELEMENT ?
                    offsetof(JITFrame, refs) + ref * sizeof(void *) :
                    offsetof(JITFrame, elements) + (ref - JIT_ELEMENT_BASE) * sizeof(JSObject *);
                assert(((g->walk_mask & (UINT64_C(1) << slot)) && g->values[input].op == JIT_PATH) ||
                       (slot + 1 == g->cursor && g->values[input].op == g->cursor_kind));
                sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(SLJIT_S0),
                               offsetof(JITFrame, refs) + slot * sizeof(void *),
                               SLJIT_MEM1(SLJIT_S0), offset);
                continue;
            }
            if (g->values[input].type == JIT_REF || g->values[input].type == JIT_UNDEF) {
                assert(to->condition == i && jit_known_truth(g, &g->values[input]));
                src[n] = (JITOperand){ SLJIT_IMM, g->values[input].type == JIT_REF, false };
            } else {
                src[n] = jit_operand(e, input);
            }
            dst[n] = jit_operand(e, i);
            if (src[n].fp == dst[n].fp && jit_overlap(src[n], dst[n]))
                continue;
            for (j = 0; j < n; j++) {
                if (jit_overlap(src[n], dst[j])) {
                    JITOperand tmp = { SLJIT_MEM1(SLJIT_SP), 8 * (e->spills + n),
                                       src[n].fp };
                    jit_move(e, tmp, src[n]);
                    src[n] = tmp;
                    break;
                }
            }
            n++;
        }
        for (i = 0; i < n; i++)
            jit_move(e, dst[i], src[i]);
        if (final && to == from + 1)
            return; // adjacent successor follows its phi moves directly
        if (to <= from)
            sljit_emit_op2(c, SLJIT_ADD32, SLJIT_R2, 0, SLJIT_R2, 0, SLJIT_IMM, 1);
    } else if (jit_backward_exit(g, dest)) {
        /* A taken branch to an enclosing loop is a completed backedge
           even when the destination is outside this OSR region. */
        sljit_emit_op2(c, SLJIT_ADD32, SLJIT_R2, 0, SLJIT_R2, 0, SLJIT_IMM, 1);
    }
    jit_patch(e, sljit_emit_jump(c, SLJIT_JUMP), dest);
}

/* Only pin literals in registers left unused by linear scan. An integer
   literal can remain an immediate for other uses and for recovery. */
static void jit_pin_literals(JITEmitter *e)
{
    JITValue *values = e->g->values;
    int i, j;
    for (i = 1; i <= e->g->value_count && e->fregisters < JIT_FREGS; i++) {
        JITValue *v = &values[i];
        if (v->op == JIT_CONST && v->type == JIT_F64) {
            e->literal_reg[i] = SLJIT_FR(2 + e->fregisters);
            v->location = JIT_REGS + e->fregisters++;
        } else if (v->type == JIT_F64 || (v->type == JIT_BOOL &&
                   (values[v->lhs].type == JIT_F64 || values[v->rhs].type == JIT_F64))) {
            if (v->op == OP_get_array_el || v->op == OP_get_array_el2)
                continue;
            for (j = 0; j < 2 && e->fregisters < JIT_FREGS; j++) {
                int id = j == 0 ? v->lhs : v->rhs;
                if (values[id].op == JIT_CONST && values[id].type == JIT_I32 &&
                    !e->literal_reg[id]) {
                    e->literal_reg[id] = SLJIT_FR(2 + e->fregisters);
                    e->fregisters++;
                }
            }
        }
    }
}

/* Fill only otherwise unused registers. A non-reloaded field is proven
   immutable by the field alias pass. Native accesses cannot resize their
   receivers. Length polls and operation counts remain at the original PC. */
static void jit_pin_invariants(JITEmitter *e)
{
    JITGraph *g = e->g;
    if (!g->backedge_count || g->direct_count || g->child)
        return;
    for (int i = 1; i <= g->value_count; i++) {
        JITValue *v = &g->values[i];
        int key;
        if (v->op == JIT_FIELD && !g->fields[v->imm].reload)
            key = JIT_METHOD_BASE + v->imm;
        else if (v->op == JIT_STRING_LENGTH || v->op == OP_get_length)
            key = v->imm;
        else
            continue;
        if (e->invariant[key]) {
            v->location = g->values[e->invariant[key]].location;
            continue;
        }
        if (v->type == JIT_F64 && e->fregisters < JIT_FREGS)
            v->location = JIT_REGS + e->fregisters++;
        else if (v->type == JIT_I32 && e->registers < JIT_REGS)
            v->location = e->registers++;
        else
            continue;
        e->invariant[key] = i;
    }
}

static JITOperand jit_as_float(JITEmitter *e, int id, int reg)
{
    JITOperand src = jit_operand(e, id);
    JITOperand tmp = { reg, 0, true };
    if (e->literal_reg[id])
        return (JITOperand){ e->literal_reg[id], 0, true };
    if (src.fp)
        return src;
    jit_move(e, tmp, src);
    return tmp;
}

static void jit_emit_float(JITEmitter *e, int id)
{
    JITValue *v = &e->g->values[id];
    struct sljit_compiler *c = e->c;
    JITOperand a = jit_as_float(e, v->lhs, SLJIT_FR0);
    JITOperand b = jit_as_float(e, v->rhs, SLJIT_FR1);
    JITOperand dst = jit_operand(e, id);
    int op = 0, cond = -1;
    switch (v->op) {
    case OP_add: op = SLJIT_ADD_F64; break;
    case OP_sub: op = SLJIT_SUB_F64; break;
    case OP_mul: op = SLJIT_MUL_F64; break;
    case OP_div: op = SLJIT_DIV_F64; break;
    case OP_lt: cond = SLJIT_ORDERED_LESS; break;
    case OP_lte: cond = SLJIT_ORDERED_LESS_EQUAL; break;
    case OP_gt: cond = SLJIT_ORDERED_GREATER; break;
    case OP_gte: cond = SLJIT_ORDERED_GREATER_EQUAL; break;
    case OP_eq: case OP_strict_eq: cond = SLJIT_ORDERED_EQUAL; break;
    case OP_neq: case OP_strict_neq: cond = SLJIT_UNORDERED_OR_NOT_EQUAL; break;
    case OP_lnot: cond = SLJIT_UNORDERED_OR_EQUAL; break;
    default: e->failed = true; return;
    }
    if (cond >= 0) {
        sljit_emit_fop1(c, SLJIT_CMP_F64 | SLJIT_SET(cond & ~1), a.op, a.arg, b.op, b.arg);
        sljit_emit_op_flags(c, SLJIT_MOV32, dst.op, dst.arg, cond);
    } else {
        /* SLJIT uses scalar SSE2 moves for a three-operand operation.
           A register-to-register MOVSD preserves the high lane, creating
           a false dependency on the previous iteration's destination. */
        if (SLJIT_IS_REG(dst.op) && SLJIT_IS_REG(a.op) && dst.op != a.op && dst.op != b.op)
            sljit_emit_fset64(c, dst.op, 0.0);
        sljit_emit_fop2(c, op, dst.op, dst.arg, a.op, a.arg, b.op, b.arg);
    }
}

/* Uint8ClampedArray uses round-to-nearest, ties to even. For x in
   [0,255], adding 2^52 rounds x to the nearest unit in binary64. */
static void jit_clamp_byte(JITEmitter *e, JITOperand src)
{
    struct sljit_compiler *c = e->c;
    struct sljit_jump *low, *high, *done;
    sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R3, 0, SLJIT_IMM, 0);
    if (src.fp) {
        sljit_emit_fset64(c, SLJIT_FR0, 0.0);
        low = sljit_emit_fcmp(c, SLJIT_UNORDERED_OR_LESS_EQUAL, src.op, src.arg, SLJIT_FR0, 0);
        sljit_emit_fset64(c, SLJIT_FR0, 255.0);
        high = sljit_emit_fcmp(c, SLJIT_ORDERED_GREATER_EQUAL, src.op, src.arg, SLJIT_FR0, 0);
        sljit_emit_fset64(c, SLJIT_FR0, 0x1p52);
        sljit_emit_fop2(c, SLJIT_ADD_F64, SLJIT_FR1, 0, src.op, src.arg, SLJIT_FR0, 0);
        sljit_emit_fop2(c, SLJIT_SUB_F64, SLJIT_FR1, 0, SLJIT_FR1, 0, SLJIT_FR0, 0);
        sljit_emit_fop1(c, SLJIT_CONV_S32_FROM_F64, SLJIT_R3, 0, SLJIT_FR1, 0);
    } else {
        low = sljit_emit_cmp(c, SLJIT_SIG_LESS_EQUAL | SLJIT_32, src.op, src.arg, SLJIT_IMM, 0);
        high = sljit_emit_cmp(c, SLJIT_SIG_GREATER_EQUAL | SLJIT_32, src.op, src.arg, SLJIT_IMM, 255);
        sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R3, 0, src.op, src.arg);
    }
    done = sljit_emit_jump(c, SLJIT_JUMP);
    sljit_set_label(high, sljit_emit_label(c));
    sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R3, 0, SLJIT_IMM, 255);
    sljit_set_label(low, sljit_emit_label(c));
    sljit_set_label(done, sljit_emit_label(c));
}

/* Truncate toward zero, keeping the low word for ToInt32. Use the same
   VM fallback for NaN and values outside (-2^63, 2^63) on both targets. */
static void jit_truncate_word(JITEmitter *e, JITOperand src, int exit_id)
{
#if SLJIT_CONV_MAX_FLOAT == SLJIT_CONV_RESULT_MAX_INT
    /* ARM64 FCVTZS saturates on overflow and produces zero for NaN. */
    sljit_emit_fop1(e->c, SLJIT_ABS_F64, SLJIT_FR0, 0, src.op, src.arg);
    sljit_emit_fset64(e->c, SLJIT_FR1, 0x1p63);
    jit_patch(e, sljit_emit_fcmp(e->c, SLJIT_UNORDERED_OR_GREATER_EQUAL,
              SLJIT_FR0, 0, SLJIT_FR1, 0), ~exit_id);
#endif
    sljit_emit_fop1(e->c, SLJIT_CONV_SW_FROM_F64, SLJIT_R3, 0, src.op, src.arg);
#if SLJIT_CONV_MAX_FLOAT == SLJIT_CONV_RESULT_MIN_INT
    /* x86-64 CVTTSD2SI returns INT64_MIN in all of these cases. */
    jit_patch(e, sljit_emit_cmp(e->c, SLJIT_EQUAL, SLJIT_R3, 0, SLJIT_IMM, INT64_MIN),
              ~exit_id);
#endif
}

/* A narrow SLJIT move to memory stores only 8 or 16 bits. Extend in
   the scratch register before writing the entire spilled i32 value. */
static void jit_load_int(struct sljit_compiler *c, int op, JITOperand dst,
                         int src, sljit_sw offset)
{
    if (op != SLJIT_MOV32 && SLJIT_IS_MEM(dst.op)) {
        sljit_emit_op1(c, op, SLJIT_R3, 0, src, offset);
        sljit_emit_op1(c, SLJIT_MOV32, dst.op, dst.arg, SLJIT_R3, 0);
    } else {
        sljit_emit_op1(c, op, dst.op, dst.arg, src, offset);
    }
}

/* R0 is a checked, zero-extended element index. Each load uses the current
   bytes, even when two differently typed views share the same buffer. */
static void jit_emit_typed(JITEmitter *e, int id, JSClassID cls)
{
    JITValue *v = &e->g->values[id];
    struct sljit_compiler *c = e->c;
    int shift = typed_array_size_log2(cls), addr = SLJIT_MEM1(SLJIT_R0);
    int op;
    if (shift)
        sljit_emit_op2(c, SLJIT_SHL, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, shift);
    sljit_emit_op2(c, SLJIT_ADD, SLJIT_R0, 0, SLJIT_R0, 0,
                   SLJIT_MEM1(SLJIT_S0), jit_frame_slot(v->imm, false).arg);
    if (v->op == OP_put_array_el) {
        JITOperand src = jit_operand(e, v->rhs);
        if (cls == JS_CLASS_FLOAT32_ARRAY || cls == JS_CLASS_FLOAT64_ARRAY) {
            src = jit_as_float(e, v->rhs, SLJIT_FR0);
            op = cls == JS_CLASS_FLOAT32_ARRAY ? SLJIT_CONV_F32_FROM_F64 : SLJIT_MOV_F64;
            sljit_emit_fop1(c, op, addr, 0, src.op, src.arg);
            return;
        }
        if (cls == JS_CLASS_UINT8C_ARRAY) {
            jit_clamp_byte(e, src);
        } else if (src.fp) {
            jit_truncate_word(e, src, v->exit_id);
        } else {
            sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R3, 0, src.op, src.arg);
        }
        op = shift == 0 ? SLJIT_MOV32_U8 : shift == 1 ? SLJIT_MOV32_U16 : SLJIT_MOV32;
        sljit_emit_op1(c, op, addr, 0, SLJIT_R3, 0);
    } else {
        JITOperand dst = jit_operand(e, id);
        switch (cls) {
        case JS_CLASS_UINT8C_ARRAY:
        case JS_CLASS_UINT8_ARRAY: op = SLJIT_MOV32_U8; break;
        case JS_CLASS_INT8_ARRAY: op = SLJIT_MOV32_S8; break;
        case JS_CLASS_UINT16_ARRAY: op = SLJIT_MOV32_U16; break;
        case JS_CLASS_INT16_ARRAY: op = SLJIT_MOV32_S16; break;
        case JS_CLASS_INT32_ARRAY: op = SLJIT_MOV32; break;
        case JS_CLASS_UINT32_ARRAY: op = SLJIT_CONV_F64_FROM_U32; break;
        case JS_CLASS_FLOAT32_ARRAY: op = SLJIT_CONV_F64_FROM_F32; break;
        case JS_CLASS_FLOAT64_ARRAY: op = SLJIT_MOV_F64; break;
        default: e->failed = true; return;
        }
        if (dst.fp)
            sljit_emit_fop1(c, op, dst.op, dst.arg, addr, 0);
        else
            jit_load_int(c, op, dst, addr, 0);
    }
}

/* R0 holds the address of a JSValue. Require a numeric tag unless the
   entry guards or a dominating access have already established one. An
   integer test may still be needed to select the load conversion. */
static void jit_emit_number(JITEmitter *e, int id, bool check_tag)
{
    JITValue *v = &e->g->values[id];
    struct sljit_compiler *c = e->c;
    int addr = SLJIT_MEM1(SLJIT_R0);
    bool store = v->op == OP_put_array_el || v->op == OP_put_field;
    struct sljit_jump *integer = NULL;
    _Static_assert(sizeof(JSValue) == 16 && offsetof(JSValue, u) == 0,
                   "JIT requires 16-byte JSValues");
    if (check_tag || (!store && v->type == JIT_F64))
        integer = sljit_emit_cmp(c, SLJIT_EQUAL, addr, offsetof(JSValue, tag),
                                 SLJIT_IMM, JS_TAG_INT);
    if (check_tag)
        jit_patch(e, sljit_emit_cmp(c, SLJIT_NOT_EQUAL, addr, offsetof(JSValue, tag),
                  SLJIT_IMM, JS_TAG_FLOAT64), ~v->exit_id);
    if (store) {
        JITOperand src = jit_operand(e, v->rhs);
        if (check_tag)
            sljit_set_label(integer, sljit_emit_label(c));
        if (src.fp) {
            sljit_emit_fop1(c, SLJIT_MOV_F64, addr, 0, src.op, src.arg);
        } else {
            sljit_emit_op1(c, SLJIT_MOV_U32, SLJIT_R3, 0, src.op, src.arg);
            sljit_emit_op1(c, SLJIT_MOV, addr, 0, SLJIT_R3, 0);
        }
        sljit_emit_op1(c, SLJIT_MOV, addr, offsetof(JSValue, tag),
                       SLJIT_IMM, src.fp ? JS_TAG_FLOAT64 : JS_TAG_INT);
    } else if (v->type == JIT_I32) {
        JITOperand dst = jit_operand(e, id);
        sljit_emit_op1(c, SLJIT_MOV32, dst.op, dst.arg, addr, 0);
    } else {
        struct sljit_jump *done;
        JITOperand dst = jit_operand(e, id);
        sljit_emit_fop1(c, SLJIT_MOV_F64, dst.op, dst.arg, addr, 0);
        done = sljit_emit_jump(c, SLJIT_JUMP);
        sljit_set_label(integer, sljit_emit_label(c));
        sljit_emit_fop1(c, SLJIT_CONV_F64_FROM_S32, dst.op, dst.arg, addr, 0);
        sljit_set_label(done, sljit_emit_label(c));
    }
}

/* R0 points at a dense JSValue. Borrow the object for this load site.
   A matching validated shape establishes the property offsets, but not
   the types of their values. Only numbers may reach JIT_FIELD. */
static void jit_emit_element(JITEmitter *e, JITValue *v)
{
    struct sljit_compiler *c = e->c;
    int index = v->imm - JIT_ELEMENT_BASE;
    int mem = SLJIT_MEM1(SLJIT_S0), obj = SLJIT_MEM1(SLJIT_R0);
    bool checked = false;
    jit_patch(e, sljit_emit_cmp(c, SLJIT_NOT_EQUAL, obj, offsetof(JSValue, tag),
              SLJIT_IMM, JS_TAG_OBJECT), ~v->exit_id);
    sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, obj, 0);
    sljit_emit_op1(c, SLJIT_MOV_U16, SLJIT_R3, 0, obj, offsetof(JSObject, class_id));
    jit_patch(e, sljit_emit_cmp(c, SLJIT_NOT_EQUAL, SLJIT_R3, 0,
              SLJIT_IMM, JS_CLASS_OBJECT), ~v->exit_id);
    sljit_emit_op1(c, SLJIT_MOV, mem, offsetof(JITFrame, elements) + index * sizeof(JSObject *),
                   SLJIT_R0, 0);
    for (int i = 0; i < e->g->field_count; i++) {
        if (e->g->fields[i].receiver != v->imm)
            continue;
        if (!checked) {
            jit_patch(e, sljit_emit_cmp(c, SLJIT_NOT_EQUAL, obj, offsetof(JSObject, shape),
                      mem, offsetof(JITFrame, shapes) + index * sizeof(JSShape *)), ~v->exit_id);
            checked = true;
        }
        sljit_emit_op2(c, SLJIT_ADD, SLJIT_R3, 0, obj, offsetof(JSObject, prop),
                       mem, offsetof(JITFrame, offsets) + i * sizeof(size_t));
        sljit_emit_op1(c, SLJIT_MOV, mem, offsetof(JITFrame, fields) + i * sizeof(JITSlot),
                       SLJIT_R3, 0);
        struct sljit_jump *integer = sljit_emit_cmp(c, SLJIT_EQUAL, SLJIT_MEM1(SLJIT_R3),
            offsetof(JSValue, tag), SLJIT_IMM, JS_TAG_INT);
        jit_patch(e, sljit_emit_cmp(c, SLJIT_NOT_EQUAL, SLJIT_MEM1(SLJIT_R3),
                  offsetof(JSValue, tag), SLJIT_IMM, JS_TAG_FLOAT64), ~v->exit_id);
        sljit_set_label(integer, sljit_emit_label(c));
    }
}

static bool jit_same_index(const JITGraph *g, int a, int b)
{
    return a == b || (g->values[a].op == JIT_CONST && g->values[b].op == JIT_CONST &&
                      g->values[a].imm == g->values[b].imm);
}

/* A successful access dominates the rest of this straight-line block.
   Receivers and lengths stay fixed until a side exit. Numeric stores
   cannot change a dense element into a non-number. Reload every value
   because aliases and overlapping typed views can still change its bits. */
static bool jit_guarded_index(JITEmitter *e, int slot, int id)
{
    const JITGraph *g = e->g;
    int prev = e->last_access[slot];
    e->last_access[slot] = id;
    return prev && g->values[prev].op != JIT_ELEMENT &&
           jit_same_index(g, g->values[prev].lhs, g->values[id].lhs);
}

static void jit_emit_array(JITEmitter *e, int id)
{
    JITValue *v = &e->g->values[id];
    struct sljit_compiler *c = e->c;
    JITOperand index = jit_operand(e, v->lhs);
    int slot = v->op == JIT_ELEMENT ? e->g->element_slots[v->imm - JIT_ELEMENT_BASE] : v->imm;
    JSClassID cls = e->g->receivers.classes[slot];
    bool checked = jit_guarded_index(e, slot, id);
    sljit_emit_op1(c, SLJIT_MOV_U32, SLJIT_R0, 0, index.op, index.arg);
    if (!checked)
        jit_patch(e, sljit_emit_cmp(c, SLJIT_GREATER_EQUAL | SLJIT_32, SLJIT_R0, 0,
                  SLJIT_MEM1(SLJIT_S0), offsetof(JITFrame, count) + slot * sizeof(uint32_t)),
                  ~v->exit_id);
    if (cls != JS_CLASS_ARRAY) {
        jit_emit_typed(e, id, cls);
        return;
    }
    sljit_emit_op2(c, SLJIT_SHL, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, 4);
    sljit_emit_op2(c, SLJIT_ADD, SLJIT_R0, 0, SLJIT_R0, 0,
                   SLJIT_MEM1(SLJIT_S0), jit_frame_slot(slot, false).arg);
    if (v->op == JIT_ELEMENT)
        jit_emit_element(e, v);
    else
        jit_emit_number(e, id, !checked);
}

static void jit_count_call(JITEmitter *e, bool direct, int argc, int flags)
{
    int mem = SLJIT_MEM1(SLJIT_S0);
    int offset = direct ? offsetof(JITFrame, direct_calls) : offsetof(JITFrame, inlined_calls);
    sljit_emit_op2(e->c, SLJIT_ADD32, mem, offset, mem, offset, SLJIT_IMM, 1);
    if (argc && e->g->common_arity < 0) {
        offset = offsetof(JITFrame, unboxed_args);
        sljit_emit_op2(e->c, SLJIT_ADD32, mem, offset, mem, offset, SLJIT_IMM, argc);
    }
    if (flags & JIT_ELIDED_CALL) {
        offset = offsetof(JITFrame, elided_allocations);
        sljit_emit_op2(e->c, SLJIT_ADD32, mem, offset, mem, offset, SLJIT_IMM, 1);
    }
    if (e->g->common_flags < 0) {
        const int offsets[] = { offsetof(JITFrame, block_inlined_calls),
            offsetof(JITFrame, object_calls), offsetof(JITFrame, method_calls),
            offsetof(JITFrame, string_inlined_calls), offsetof(JITFrame, nested_inlined_calls) };
        for (int i = 0; i < 5; i++) {
            if (flags & (1 << i))
                sljit_emit_op2(e->c, SLJIT_ADD32, mem, offsets[i], mem, offsets[i], SLJIT_IMM, 1);
        }
    }
}

/* Resume before the expiring instruction. The VM performs the poll and
   handles any reentry, mutation or exception on its normal path. */
static void jit_emit_polls(JITEmitter *e, int exit_id, int count)
{
    struct sljit_compiler *c = e->c;
    jit_patch(e, sljit_emit_cmp(c, SLJIT_SIG_LESS_EQUAL | SLJIT_32,
              SLJIT_R1, 0, SLJIT_IMM, count), ~exit_id);
    sljit_emit_op2(c, SLJIT_SUB32, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, count);
}

static void jit_emit_poll(JITEmitter *e, int exit_id)
{
    jit_emit_polls(e, exit_id, 1);
}

static void jit_spill_state(JITEmitter *e, int i)
{
    JITGraph *g = e->g;
    JITState *s = &g->exits[i].state;
    bool returning = g->exits[i].info.kind == JIT_RETURN;
    struct sljit_compiler *c = e->c;
    int j;
    int first = returning || g->exits[i].info.kind == JIT_INVOKE ? g->slot_count : 0;
    for (j = first; j < g->slot_count + s->depth; j++) {
        JITType type = g->values[s->ids[j]].type;
        if (g->child && returning)
            type = g->result_type;
        if (type == JIT_REF || type == JIT_UNDEF || type == JIT_VIRTUAL || (j < g->slot_count &&
            ((g->slot[j] >= JIT_ARG && !(g->mutable_args & (UINT64_C(1) << j))) ||
             (s->uninitialized & (UINT64_C(1) << j)))))
            continue;
        jit_move(e, jit_frame_slot(j, type == JIT_F64), jit_operand(e, s->ids[j]));
    }
    sljit_emit_op1(c, SLJIT_MOV32, SLJIT_MEM1(SLJIT_S0),
                   offsetof(JITFrame, budget), SLJIT_R1, 0);
    if (!g->child)
        sljit_emit_op1(c, SLJIT_MOV32, SLJIT_MEM1(SLJIT_S0),
                       offsetof(JITFrame, iterations), SLJIT_R2, 0);
}

#include "direct.inc"
#include "math-emit.inc"

static void jit_count_operation(JITEmitter *e, int offset)
{
    int mem = SLJIT_MEM1(SLJIT_S0);
    sljit_emit_op2(e->c, SLJIT_ADD32, mem, offset, mem, offset, SLJIT_IMM, 1);
}

/* Bounds precede the poll so an invalid index resumes the original call
   without consuming a poll twice. R0 carries the zero-extended index
   through the poll. strv() has already resolved slices and indirect data. */
static void jit_emit_char_code(JITEmitter *e, int id)
{
    struct sljit_compiler *c = e->c;
    JITValue *v = &e->g->values[id];
    JITOperand dst = jit_operand(e, id);
    int mem = SLJIT_MEM1(SLJIT_S0);
    struct sljit_jump *wide, *done;
    jit_emit_poll(e, v->exit_id);
    sljit_emit_op1(c, SLJIT_MOV, SLJIT_R3, 0, mem, jit_frame_slot(v->imm, false).arg);
    wide = sljit_emit_cmp(c, SLJIT_NOT_EQUAL | SLJIT_32, mem,
        offsetof(JITFrame, count) + v->imm * sizeof(uint32_t), SLJIT_IMM, 0);
    jit_load_int(c, SLJIT_MOV32_U8, dst, SLJIT_MEM2(SLJIT_R3, SLJIT_R0), 0);
    done = sljit_emit_jump(c, SLJIT_JUMP);
    sljit_set_label(wide, sljit_emit_label(c));
    jit_load_int(c, SLJIT_MOV32_U16, dst, SLJIT_MEM2(SLJIT_R3, SLJIT_R0), 1);
    sljit_set_label(done, sljit_emit_label(c));
    jit_count_operation(e, offsetof(JITFrame, string_ops));
}

static void jit_guard_truthy_node(JITEmitter *e, int exit_id)
{
    struct sljit_compiler *c = e->c;
    int obj = SLJIT_MEM1(SLJIT_R0);
    /* A host may mark an ordinary object as falsy. Derive the bit from
       the actual compiler layout instead of assuming bitfield order. */
    JSObject sample;
    memset(&sample, 0, sizeof(sample));
    sample.is_HTMLDDA = 1;
    for (size_t i = 0; i < offsetof(JSObject, class_id); i++) {
        uint8_t mask = ((const uint8_t *)&sample)[i];
        if (mask) {
            sljit_emit_op1(c, SLJIT_MOV_U8, SLJIT_R3, 0, obj, i);
            sljit_emit_op2u(c, SLJIT_AND32 | SLJIT_SET_Z, SLJIT_R3, 0, SLJIT_IMM, mask);
            jit_patch(e, sljit_emit_jump(c, SLJIT_NOT_ZERO), ~exit_id);
        }
    }
}

#include "walk.inc"

/* The OSR local roots the original chain. Follow a data link only if
   the new object shares the current validated shape. Guard numeric tags
   at every use. A miss restores the previous node before the field read. */
static void jit_emit_cursor(JITEmitter *e, int id)
{
    struct sljit_compiler *c = e->c;
    JITValue *v = &e->g->values[id];
    int mem = SLJIT_MEM1(SLJIT_S0), obj = SLJIT_MEM1(SLJIT_R0);
    int offset = v->op == JIT_LINK ? offsetof(JITFrame, link_offset) :
                 offsetof(JITFrame, offsets) + v->imm * sizeof(size_t);
    sljit_emit_op1(c, SLJIT_MOV, SLJIT_R3, 0, mem,
                   offsetof(JITFrame, refs) + (e->g->cursor - 1) * sizeof(void *));
    sljit_emit_op2(c, SLJIT_ADD, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_R3),
                   offsetof(JSObject, prop), mem, offset);
    if (v->op == JIT_CURSOR_FIELD) {
        jit_emit_number(e, id, true);
        return;
    }
    jit_patch(e, sljit_emit_cmp(c, SLJIT_NOT_EQUAL, obj, offsetof(JSValue, tag),
              SLJIT_IMM, JS_TAG_OBJECT), ~v->exit_id);
    sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, obj, 0);
    jit_patch(e, sljit_emit_cmp(c, SLJIT_NOT_EQUAL, obj, offsetof(JSObject, shape),
              SLJIT_MEM1(SLJIT_R3), offsetof(JSObject, shape)), ~v->exit_id);
    sljit_emit_op1(c, SLJIT_MOV_U16, SLJIT_R3, 0, obj, offsetof(JSObject, class_id));
    jit_patch(e, sljit_emit_cmp(c, SLJIT_NOT_EQUAL, SLJIT_R3, 0,
              SLJIT_IMM, JS_CLASS_OBJECT), ~v->exit_id);
    jit_guard_truthy_node(e, v->exit_id);
    sljit_emit_op1(c, SLJIT_MOV, mem, offsetof(JITFrame, refs) + v->imm * sizeof(void *),
                   SLJIT_R0, 0);
    jit_count_operation(e, offsetof(JITFrame, nested_reads));
}

static void jit_emit_value(JITEmitter *e, int id)
{
    JITValue *v = &e->g->values[id];
    struct sljit_compiler *c = e->c;
    JITOperand a, b, dst;
    int op = 0, cond = -1, flags;
    switch (v->op) {
    case JIT_PHI: case JIT_METHOD: return;
    case JIT_CAPTURE:
        jit_move(e, jit_operand(e, id), jit_frame_slot(JIT_METHOD_BASE + v->imm, true));
        return;
    case JIT_HAS:
        if (v->exit_id >= 0) {
            /* A nested .call must exit before consuming either poll. */
            jit_emit_polls(e, v->exit_id, e->g->fields[v->imm].polls);
            jit_count_operation(e, offsetof(JITFrame, intrinsic_calls));
        }
        dst = jit_operand(e, id);
        sljit_emit_op1(c, SLJIT_MOV32, dst.op, dst.arg, SLJIT_MEM1(SLJIT_S0),
                       offsetof(JITFrame, fields) + v->imm * sizeof(JITSlot));
        return;
    case JIT_HELPER_POLL:
        jit_emit_poll(e, v->exit_id);
        return;
    case JIT_LINK: case JIT_CURSOR_FIELD:
        jit_emit_cursor(e, id);
        return;
    case JIT_PATH:
        jit_count_operation(e, offsetof(JITFrame, nested_reads));
        return;
    case JIT_IDENTITY:
        /* Distinct strings can compare equal. Only decide by identity
           when the pointers match or the lengths are different. */
        if (v->exit_id >= 0) {
            int left = e->g->values[v->lhs].imm, right = e->g->values[v->rhs].imm;
            int mem = SLJIT_MEM1(SLJIT_S0);
            struct sljit_jump *different = sljit_emit_cmp(c, SLJIT_NOT_EQUAL | SLJIT_32,
                mem, offsetof(JITFrame, length) + left * sizeof(int32_t),
                mem, offsetof(JITFrame, length) + right * sizeof(int32_t));
            jit_patch(e, sljit_emit_cmp(c, SLJIT_NOT_EQUAL,
                mem, offsetof(JITFrame, refs) + left * sizeof(void *),
                mem, offsetof(JITFrame, refs) + right * sizeof(void *)), ~v->exit_id);
            sljit_set_label(different, sljit_emit_label(c));
        }
        dst = jit_operand(e, id);
        sljit_emit_op2u(c, SLJIT_SUB | SLJIT_SET_Z,
                        SLJIT_MEM1(SLJIT_S0), offsetof(JITFrame, refs) +
                            sizeof(void *) * e->g->values[v->lhs].imm,
                        SLJIT_MEM1(SLJIT_S0), offsetof(JITFrame, refs) +
                            sizeof(void *) * e->g->values[v->rhs].imm);
        sljit_emit_op_flags(c, SLJIT_MOV32, dst.op, dst.arg,
                            v->imm == OP_strict_eq ? SLJIT_EQUAL : SLJIT_NOT_EQUAL);
        return;
    case JIT_STRING_BOUNDS:
        a = jit_operand(e, v->lhs);
        sljit_emit_op1(c, SLJIT_MOV_U32, SLJIT_R0, 0, a.op, a.arg);
        if (!jit_guarded_index(e, v->imm, id))
            jit_patch(e, sljit_emit_cmp(c, SLJIT_GREATER_EQUAL | SLJIT_32, SLJIT_R0, 0,
                      SLJIT_MEM1(SLJIT_S0), offsetof(JITFrame, length) + v->imm * sizeof(int32_t)),
                      ~v->exit_id);
        return;
    case JIT_CHAR_CODE:
        jit_emit_char_code(e, id);
        return;
    case JIT_MATH:
        jit_emit_math(e, id);
        return;
    case JIT_INLINE_BEGIN:
        if (e->g->exits[v->exit_id].restore_budget) {
            /* The inlined branches consume a path-dependent number of
               polls. Restore the original count if any of them exits. */
            sljit_emit_op1(c, SLJIT_MOV32, SLJIT_MEM1(SLJIT_S0),
                           offsetof(JITFrame, saved_budget), SLJIT_R1, 0);
            jit_emit_poll(e, v->exit_id);
            return;
        }
        /* Delay charging the call poll until the pure callee commits.
           An overflow can then retry the original call exactly once. */
        jit_patch(e, sljit_emit_cmp(c, SLJIT_SIG_LESS_EQUAL | SLJIT_32,
                  SLJIT_R1, 0, SLJIT_IMM, 1), ~v->exit_id);
        return;
    case JIT_INLINE_END:
        if (!((v->imm >> 8) & JIT_EAGER_POLL))
            sljit_emit_op2(c, SLJIT_SUB32, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, 1);
        jit_count_call(e, false, v->imm & 255, v->imm >> 8);
        return;
    case JIT_CALLBACK:
        jit_emit_callback(e, id);
        return;
    case JIT_DIRECT:
        jit_emit_direct(e, id);
        return;
    case JIT_CONST:
        if (v->type == JIT_F64 && !e->literal_reg[id]) {
            dst = jit_operand(e, id);
            if (SLJIT_IS_REG(dst.op)) {
                sljit_emit_fset64(c, dst.op, v->number);
            } else {
                sljit_emit_fset64(c, SLJIT_FR0, v->number);
                sljit_emit_fop1(c, SLJIT_MOV_F64, dst.op, dst.arg, SLJIT_FR0, 0);
            }
        }
        return;
    case JIT_FIELD: case OP_put_field: {
        if (v->op == JIT_FIELD && e->invariant[JIT_METHOD_BASE + v->imm])
            return;
        int offset = offsetof(JITFrame, fields) + v->imm * sizeof(JITSlot);
        JITGraph *owner = e->g;
        int base = SLJIT_S0;
        if (owner->child) {
            assert(v->op == JIT_FIELD);
            owner = owner->parent;
            base = SLJIT_R3;
            sljit_emit_op1(c, SLJIT_MOV, base, 0, SLJIT_MEM1(SLJIT_S0),
                           offsetof(JITFrame, caller));
        }
        if (owner->fields[v->imm].reload) {
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(base), offset);
            jit_emit_number(e, id, false);
        } else {
            assert(v->op == JIT_FIELD);
            dst = jit_operand(e, id);
            jit_move(e, dst, (JITOperand){ SLJIT_MEM1(base), offset, dst.fp });
        }
        return;
    }
    case JIT_STRING_LENGTH: case OP_get_length:
        if (v->op == JIT_STRING_LENGTH)
            jit_count_operation(e, offsetof(JITFrame, string_ops));
        if (v->exit_id >= 0)
            jit_emit_poll(e, v->exit_id);
        if (e->invariant[v->imm])
            return;
        dst = jit_operand(e, id);
        sljit_emit_op1(c, SLJIT_MOV32, dst.op, dst.arg, SLJIT_MEM1(SLJIT_S0),
                       offsetof(JITFrame, length) + v->imm * sizeof(int32_t));
        return;
    case JIT_ELEMENT: case OP_get_array_el: case OP_get_array_el2: case OP_put_array_el:
        jit_emit_array(e, id);
        return;
    case JIT_TRUNCATE:
        jit_truncate_word(e, jit_operand(e, v->lhs), v->exit_id);
        dst = jit_operand(e, id);
        sljit_emit_op1(c, SLJIT_MOV32, dst.op, dst.arg, SLJIT_R3, 0);
        return;
    case OP_neg:
        dst = jit_operand(e, id);
        a = jit_operand(e, v->lhs);
        sljit_emit_fop1(c, SLJIT_NEG_F64, dst.op, dst.arg, a.op, a.arg);
        return;
    }
    if (v->type == JIT_F64 || e->g->values[v->lhs].type == JIT_F64 ||
        e->g->values[v->rhs].type == JIT_F64) {
        jit_emit_float(e, id);
        return;
    }
    switch (v->op) {
    case OP_add: op = SLJIT_ADD32 | SLJIT_SET_OVERFLOW; break;
    case OP_sub: op = SLJIT_SUB32 | SLJIT_SET_OVERFLOW; break;
    case OP_mul: op = SLJIT_MUL32 | SLJIT_SET_OVERFLOW; break;
    case OP_shl: op = SLJIT_MSHL32; break;
    case OP_sar: op = SLJIT_MASHR32; break;
    case OP_shr: op = SLJIT_MLSHR32; break;
    case OP_and: op = SLJIT_AND32; break;
    case OP_or: op = SLJIT_OR32; break;
    case OP_xor: op = SLJIT_XOR32; break;
    case OP_lt: cond = SLJIT_SIG_LESS; break;
    case OP_lte: cond = SLJIT_SIG_LESS_EQUAL; break;
    case OP_gt: cond = SLJIT_SIG_GREATER; break;
    case OP_gte: cond = SLJIT_SIG_GREATER_EQUAL; break;
    case OP_eq: case OP_strict_eq: case OP_lnot: cond = SLJIT_EQUAL; break;
    case OP_neq: case OP_strict_neq: cond = SLJIT_NOT_EQUAL; break;
    default: e->failed = true; return;
    }
    a = jit_operand(e, v->lhs);
    b = jit_operand(e, v->rhs);
    dst = jit_operand(e, id);
    if (cond >= 0) {
        flags = cond <= SLJIT_NOT_EQUAL ? SLJIT_SET_Z : SLJIT_SET(cond & ~1);
        sljit_emit_op2u(c, SLJIT_SUB32 | flags, a.op, a.arg, b.op, b.arg);
        sljit_emit_op_flags(c, SLJIT_MOV32, dst.op, dst.arg, cond);
        return;
    }
    sljit_emit_op2(c, op, dst.op, dst.arg, a.op, a.arg, b.op, b.arg);
    if (v->exit_id < 0)
        return;
    if (v->op == OP_shr) {
        /* Unsigned results >= 2^31 need a floating point JSValue. */
        jit_patch(e, sljit_emit_cmp(c, SLJIT_SIG_LESS | SLJIT_32,
                  dst.op, dst.arg, SLJIT_IMM, 0), ~v->exit_id);
        return;
    }
    jit_patch(e, sljit_emit_jump(c, SLJIT_OVERFLOW), ~v->exit_id);
    if (v->op == OP_mul) {
        /* A zero product with a negative operand is JS -0. */
        struct sljit_jump *nonzero = sljit_emit_cmp(c, SLJIT_NOT_EQUAL | SLJIT_32,
                                                    dst.op, dst.arg, SLJIT_IMM, 0);
        sljit_emit_op2(c, SLJIT_OR32, SLJIT_R0, 0, a.op, a.arg, b.op, b.arg);
        jit_patch(e, sljit_emit_cmp(c, SLJIT_SIG_LESS | SLJIT_32,
                  SLJIT_R0, 0, SLJIT_IMM, 0), ~v->exit_id);
        sljit_set_label(nonzero, sljit_emit_label(c));
    }
}

static void jit_emit_terminator(JITEmitter *e, JITBlock *block)
{
    struct sljit_compiler *c = e->c;
    if (block->poll >= 0)
        jit_emit_poll(e, block->poll);
    if (block->condition) {
        JITOperand test = jit_operand(e, block->condition);
        struct sljit_jump *taken;
        if (test.fp) {
            int cond = block->invert ? SLJIT_UNORDERED_OR_EQUAL : SLJIT_ORDERED_NOT_EQUAL;
            sljit_emit_fset64(c, SLJIT_FR0, 0.0);
            taken = sljit_emit_fcmp(c, cond, test.op, test.arg, SLJIT_FR0, 0);
        } else {
            int cond = block->invert ? SLJIT_EQUAL : SLJIT_NOT_EQUAL;
            taken = sljit_emit_cmp(c, cond | SLJIT_32, test.op, test.arg, SLJIT_IMM, 0);
        }
        /* A forward edge without phi moves can branch directly to its
           label. Backedges still need their iteration increment. */
        JITGraph *g = e->g;
        int dest = block->target[0];
        JITBlock *to = dest < 0 ? NULL : &g->blocks[dest];
        if (to ? to > block && (to->first == to->limit || g->values[to->first].op != JIT_PHI)
               : !jit_backward_exit(g, dest)) {
            jit_patch(e, taken, dest);
            jit_emit_edge(e, block, block->target[1], true);
            return;
        }
        jit_emit_edge(e, block, block->target[1], false);
        sljit_set_label(taken, sljit_emit_label(c));
    }
    jit_emit_edge(e, block, block->target[0], true);
}

#include "permutation.inc"

static bool jit_lower(JITEmitter *e)
{
    struct sljit_compiler *c = e->c;
    JITGraph *g = e->g;
    int i, j;
    if (!jit_allocate(e))
        return false;
    if (g->has_float)
        jit_pin_literals(e);
    jit_pin_invariants(e);
    sljit_emit_enter(c, 0, SLJIT_ARGS1(W, P), (e->registers + 4) |
                     SLJIT_ENTER_FLOAT(g->has_float ? e->fregisters + 2 : 0), 1,
                     jit_local_size(e));
    sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R1, 0, SLJIT_MEM1(SLJIT_S0),
                   offsetof(JITFrame, budget));
    if (!g->child)
        sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R2, 0, SLJIT_IMM, 0);
    if (g->has_float) {
        for (i = 1; i <= g->value_count; i++) {
            JITValue *v = &g->values[i];
            if (e->literal_reg[i])
                sljit_emit_fset64(c, e->literal_reg[i], v->type == JIT_F64 ? v->number : v->imm);
        }
    }
    for (i = 0; i < JIT_METHOD_BASE + g->field_count; i++) {
        if (!e->invariant[i])
            continue;
        JITOperand dst = jit_operand(e, e->invariant[i]);
        int offset = i < JIT_METHOD_BASE ? offsetof(JITFrame, length) + i * sizeof(int32_t)
            : offsetof(JITFrame, fields) + (i - JIT_METHOD_BASE) * sizeof(JITSlot);
        jit_move(e, dst, (JITOperand){ SLJIT_MEM1(SLJIT_S0), offset, dst.fp });
    }
    for (i = 0; i < g->slot_count; i++) {
        if (g->input[i] != JIT_REF && g->input[i] != JIT_UNDEF)
            jit_move(e, jit_operand(e, g->blocks[0].in.ids[i]),
                     jit_frame_slot(i, g->input[i] == JIT_F64));
    }

    for (i = 0; i < g->block_count; i++) {
        JITBlock *block = &g->blocks[i];
        if (!block->successors)
            continue;
        memset(e->last_access, 0, sizeof(e->last_access));
        e->blocks[i] = sljit_emit_label(c);
        if (i == 0 && g->walk_mask)
            jit_emit_walk(e);
        if (jit_emit_permutation(e)) {
            jit_emit_terminator(e, block);
            continue;
        }
        for (j = block->first; j < block->limit; j++) {
            JITValue *v = &g->values[j];
            jit_emit_value(e, j);
            if (v->op == JIT_INLINE_BEGIN && v->imm) {
                /* The final block is the continuation's result phi.
                   Its moves are performed on the inlined return edges. */
                for (int k = v->imm; k < JIT_MAX_BLOCKS; k++) {
                    JITBlock *inner = &g->blocks[k];
                    memset(e->last_access, 0, sizeof(e->last_access));
                    e->blocks[k] = sljit_emit_label(c);
                    if (!inner->successors) {
                        j = inner->limit - 1;
                        break;
                    }
                    for (int n = inner->first; n < inner->limit; n++)
                        jit_emit_value(e, n);
                    jit_emit_terminator(e, inner);
                }
            }
        }
        jit_emit_terminator(e, block);
    }

    for (i = 0; i < g->exit_count; i++) {
        if (!e->live_exit[i])
            continue;
        e->exits[i] = sljit_emit_label(c);
        bool returning = g->exits[i].info.kind == JIT_RETURN;
        if (g->exits[i].restore_budget)
            sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R1, 0, SLJIT_MEM1(SLJIT_S0),
                           offsetof(JITFrame, saved_budget));
        if (g->child && !returning) {
            /* Child locals are private. Retry with the original caller
               arguments and budget instead of spilling a second VM frame. */
            sljit_emit_return(c, SLJIT_MOV, SLJIT_IMM,
                              g->exits[i].info.kind == JIT_POLL ? JIT_CHILD_POLL : i);
            continue;
        }
        jit_spill_state(e, i);
        sljit_emit_return(c, SLJIT_MOV, SLJIT_IMM, g->child ? JIT_CHILD_RETURN : i);
    }
    if (e->failed || sljit_get_compiler_error(c))
        return false;
    for (i = 0; i < e->count; i++) {
        int dest = e->destination[i];
        sljit_set_label(e->patch[i], dest < 0 ? e->exits[~dest] : e->blocks[dest]);
    }
    return true;
}

static JITCode *jit_emit(JSRuntime *rt, JITGraph *g)
{
    JITEmitter *e;
    JITCode *code = NULL;
    JITAllocation allocation = { rt, 0 };
    int exit_count = g->child ? 0 : g->exit_count;
    size_t dependency_bytes = g->dependency_count * sizeof(JITDependency);
    size_t method_bytes = g->method_count * sizeof(JITMethod);
    size_t path_bytes = g->path_count * sizeof(JITPath);
    size_t target_bytes = (g->direct_count || g->inline_count || g->method_count) ?
                          g->slot_count * sizeof(uint64_t) : 0;
    int i;
    e = js_mallocz_rt(rt, sizeof(*e));
    if (!e)
        return NULL;
    e->g = g;
    e->c = sljit_create_compiler(rt);
    if (!e->c)
        goto done;
    if (!jit_lower(e))
        goto done;
    code = js_mallocz_rt(rt, sizeof(*code) + exit_count * sizeof(JITExit) +
                         target_bytes + dependency_bytes + method_bytes +
                         path_bytes + g->field_count * sizeof(JITField) +
                         g->recipe_count * sizeof(JITRecipe));
    if (!code)
        goto done;
    code->entry = sljit_generate_code(e->c, 0, &allocation);
    if (!code->entry) {
        js_free_rt(rt, code);
        code = NULL;
        goto done;
    }
    code->bytes = sljit_get_generated_code_size(e->c);
    code->mapped = allocation.bytes;
    code->slot_count = g->slot_count;
    code->callback = g->callback_count != 0;
    code->partial = g->function && g->partial;
    code->inline_char_code = g->inline_char_code;
    code->inline_slice = g->inline_slice;
    code->walk_mask = g->walk_mask;
    code->dead_inputs = g->function ? 0 : g->blocks[0].dead;
    code->has_aux_guards = g->walk_mask || g->path_count || g->inline_char_code || g->inline_slice ||
                           g->method_count || g->dependency_count;
    code->cursor = g->cursor;
#ifdef CONFIG_JIT_TDZ_CURSOR
    code->tdz_cursor = g->tdz_cursor;
#endif
    code->end = g->end;
    memcpy(code->slot, g->slot, sizeof(code->slot));
    memcpy(code->input, g->input, sizeof(code->input));
    code->receivers = g->receivers;
    code->field_count = g->field_count;
    uint8_t *tail = (uint8_t *)(code->exits + exit_count);
    code->recipe_count = g->recipe_count;
    code->recipes = (JITRecipe *)tail;
    memcpy(code->recipes, g->recipes, g->recipe_count * sizeof(JITRecipe));
    tail += g->recipe_count * sizeof(JITRecipe);
    code->dependency_count = g->dependency_count;
    code->dependencies = (JITDependency *)tail;
    memcpy(code->dependencies, g->dependencies, dependency_bytes);
    tail += dependency_bytes;
    if (target_bytes) {
        code->common_arity = g->common_arity;
        code->common_flags = g->common_flags;
        code->targets = (uint64_t *)tail;
        memcpy(code->targets, g->targets, target_bytes);
    }
    code->method_count = g->method_count;
    code->methods = (JITMethod *)(tail + target_bytes);
    memcpy(code->methods, g->methods, method_bytes);
    memcpy(code->element_slots, g->element_slots, sizeof(code->element_slots));
    code->path_count = g->path_count;
    code->paths = (JITPath *)(tail + target_bytes + method_bytes);
    memcpy(code->paths, g->paths, path_bytes);
    code->fields = (JITField *)(tail + target_bytes + method_bytes + path_bytes);
    memcpy(code->fields, g->fields, g->field_count * sizeof(JITField));
    /* A field may originate in an inlined callee collected before its
       caller. Retain the atom independently of the callee's bytecode. */
    for (i = 0; i < code->field_count; i++)
        JS_DupAtomRT(rt, code->fields[i].atom);
    for (i = 0; i < code->path_count; i++)
        JS_DupAtomRT(rt, code->paths[i].atom);
    for (i = 0; i < exit_count; i++) {
        code->exits[i] = g->exits[i].info;
        if (g->carried_int) {
            for (int j = 0; j < g->slot_count; j++)
                if (g->exits[i].state.ids[j] == j + 1)
                    code->exits[i].carried_int |= g->carried_int & (UINT64_C(1) << j);
        }
    }
done:
    if (e->c)
        sljit_free_compiler(e->c);
    js_free_rt(rt, e);
    return code;
}

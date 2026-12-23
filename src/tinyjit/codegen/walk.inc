/* The VM retains the original graph roots for this read-only OSR region.
   On a backedge the reference phis have advanced to the previous links.
   Rebuild those links in dependency order and guard every node against
   the shape witnessed by this activation. Fail before executing the body. */
static void jit_emit_walk(JITEmitter *e)
{
    JITGraph *g = e->g;
    struct sljit_compiler *c = e->c;
    int miss = ~g->walk_exit;
    int mem = SLJIT_MEM1(SLJIT_S0), obj = SLJIT_MEM1(SLJIT_R0);
    for (int i = 0; i < g->path_count; i++) {
        int receiver = g->paths[i].receiver;
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, mem,
                       offsetof(JITFrame, refs) + receiver * sizeof(void *));
        sljit_emit_op2(c, SLJIT_ADD, SLJIT_R0, 0, obj, offsetof(JSObject, prop),
                       mem, offsetof(JITFrame, path_offsets) + i * sizeof(size_t));
        jit_patch(e, sljit_emit_cmp(c, SLJIT_NOT_EQUAL, obj, offsetof(JSValue, tag),
                  SLJIT_IMM, JS_TAG_OBJECT), miss);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, obj, 0);
        jit_patch(e, sljit_emit_cmp(c, SLJIT_NOT_EQUAL, obj, offsetof(JSObject, shape),
                  mem, offsetof(JITFrame, walk_shape)), miss);
        sljit_emit_op1(c, SLJIT_MOV_U16, SLJIT_R3, 0, obj, offsetof(JSObject, class_id));
        jit_patch(e, sljit_emit_cmp(c, SLJIT_NOT_EQUAL, SLJIT_R3, 0,
                  SLJIT_IMM, JS_CLASS_OBJECT), miss);
        jit_guard_truthy_node(e, g->walk_exit);
        sljit_emit_op1(c, SLJIT_MOV, mem, offsetof(JITFrame, refs) +
                       (i + JIT_PATH_BASE) * sizeof(void *), SLJIT_R0, 0);
    }
    for (int i = 0; i < g->field_count; i++) {
        int receiver = g->fields[i].receiver;
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, mem,
                       offsetof(JITFrame, refs) + receiver * sizeof(void *));
        sljit_emit_op2(c, SLJIT_ADD, SLJIT_R0, 0, obj, offsetof(JSObject, prop),
                       mem, offsetof(JITFrame, offsets) + i * sizeof(size_t));
        struct sljit_jump *integer = sljit_emit_cmp(c, SLJIT_EQUAL, obj,
            offsetof(JSValue, tag), SLJIT_IMM, JS_TAG_INT);
        jit_patch(e, sljit_emit_cmp(c, SLJIT_NOT_EQUAL, obj, offsetof(JSValue, tag),
                  SLJIT_IMM, JS_TAG_FLOAT64), miss);
        sljit_set_label(integer, sljit_emit_label(c));
        sljit_emit_op1(c, SLJIT_MOV, mem, offsetof(JITFrame, fields) +
                       i * sizeof(JITSlot), SLJIT_R0, 0);
    }
}

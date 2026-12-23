/* TinyJIT. Included after short_opcode_info in quickjs.c.
 *
 * Compile an entry region (whole or partial function), or an OSR region
 * starting at an observed empty-stack backedge target. Unsupported paths
 * resume in the VM with the state before the first uncompiled opcode.
 * Bounds cap work and scratch memory even for very large source functions.
 */
enum {
    JIT_MAX_BYTES = 1024,
    JIT_MAX_BLOCKS = 64,
    JIT_MAX_SLOTS = 64,
    JIT_MAX_FIELDS = 16,
    JIT_MAX_INITIALIZERS = 8,
    JIT_MAX_LAYOUTS = 4,
    JIT_MAX_STACK = 16,
    JIT_MAX_VALUES = 1024,
    JIT_MAX_EXITS = 192,
    JIT_MAX_CALLS = 8,
    JIT_INLINE_DEPTH = 3,
    JIT_MAX_ARGS = 8,
    JIT_INLINE_LIMIT = 8,
    JIT_INLINE_BLOCKS = 6,
    JIT_BLOCK_VALUES = 18,
    JIT_PATH_VALUES = 48,
    JIT_PATH_BLOCKS = 18,
    JIT_MAX_PATHS = 8,
    JIT_PATH_BASE = JIT_MAX_SLOTS,
    JIT_METHOD_BASE = JIT_PATH_BASE + JIT_MAX_PATHS,
    JIT_ELEMENT_BASE = JIT_METHOD_BASE + JIT_MAX_CALLS,
    JIT_MAX_REFS = JIT_ELEMENT_BASE + JIT_MAX_CALLS,
    JIT_ARG = 65536, // slot IDs below this refer to locals
    JIT_CLOSURE = 2 * JIT_ARG,
    JIT_GLOBAL = 3 * JIT_ARG,
    JIT_PHI = OP_COUNT,
    JIT_CONST,
    JIT_FIELD,
    JIT_INLINE_BEGIN,
    JIT_INLINE_END,
    JIT_DIRECT,
    JIT_CALLBACK,
    JIT_METHOD,
    JIT_MATH,
    JIT_ELEMENT,
    JIT_PATH,
    JIT_IDENTITY,
    JIT_STRING_LENGTH,
    JIT_STRING_BOUNDS,
    JIT_CHAR_CODE,
    JIT_LINK,
    JIT_CURSOR_FIELD,
    JIT_TRUNCATE,
    JIT_HELPER_POLL,
    JIT_HAS,
    JIT_CAPTURE,
    JIT_BLOCK_CALL = 1,
    JIT_OBJECT_CALL = 2,
    JIT_METHOD_CALL = 4,
    JIT_STRING_CALL = 8,
    JIT_NESTED_CALL = 16,
    JIT_EAGER_POLL = 32,
    JIT_ELIDED_CALL = 64,
};

typedef enum {
    JIT_INVOKE, JIT_LEAVE, JIT_POLL, JIT_OVERFLOW, JIT_ARRAY_MISS, JIT_TYPED_MISS, JIT_RETURN,
    JIT_CALL_MISS, JIT_STRING_MISS, JIT_LINK_MISS, JIT_HOT_EXIT, JIT_COMMITTED,
} JITExitKind;

typedef enum {
    JIT_I32, JIT_F64, JIT_BOOL, JIT_REF, JIT_UNDEF, JIT_VIRTUAL, JIT_SAVED_REF,
} JITType;

_Static_assert(JIT_SAVED_REF + JIT_MAX_REFS <= UINT8_MAX, "JIT restore tag too small");
_Static_assert(JIT_MAX_SLOTS <= 64, "JIT slot masks too small");

static bool jit_numeric(JITType type)
{
    return type == JIT_I32 || type == JIT_F64;
}

typedef struct {
    int pc;
    uint64_t uninitialized;
    /* Primitive JITType, or JIT_SAVED_REF plus a borrowed frame index. */
    uint8_t restore[JIT_MAX_SLOTS + JIT_MAX_STACK];
    uint64_t carried_int; // previous iteration, only after a taken backedge
    uint8_t depth, kind, recipe, extra, pending_store;
    bool discard;
} JITExit;

/* Names come from this function's bytecode. A nonzero source denotes
   a primitive string slot + 1, with normalized slice endpoints. */
typedef struct {
    JSShape *shape; // owned only by installed function code
    uint8_t source;
    JSAtom names[JIT_MAX_INITIALIZERS];
} JITRecipe;

typedef struct {
    int inputs[JIT_MAX_INITIALIZERS];
    int block, count;
} JITInitializer;

typedef union {
    int32_t i32;
    double f64;
    JSValue *elements;
    void *data;
} JITSlot;

/* A shape can change in place or be collected. Each PIC entry records
   layout data, never a heap address. The bytecode owns the atom. */
typedef struct {
    int offset, count;
    uint32_t hash;
    uint8_t flags;
    bool hashed;
} JITLayout;

typedef struct {
    JSAtom atom;
    uint8_t receiver, layout_count, string_source;
    uint8_t has_key, polls; // string slot + 1 for presence tests, 0 for field access
    bool read, written, fp, store_fp;
    bool reload; // a potentially aliased receiver writes the same atom
    JITLayout layouts[JIT_MAX_LAYOUTS];
} JITField;

typedef struct {
    JSClassID classes[JIT_MAX_REFS];
    uint64_t length_mask, write_mask, undefined_args, probe_mask;
} JITReceivers;

typedef struct {
    uint64_t target;
    JSAtom atom;
    int receiver, intrinsic;
} JITMethod;

/* Path atoms may come from inlined functions. JITCode owns the names
   independently but never a pointer into the live object graph. */
typedef struct {
    JSAtom atom;
    int offset; // last own data slot, recheck its name and descriptor on every entry
    uint8_t receiver;
    uint8_t boolean; // 0 for a reference, otherwise the guarded value + 1
} JITPath;

/* A binding can change while its bytecode stays fixed. A nonnegative
   owner identifies a guarded frame slot or method, ~i an earlier dependency. */
typedef struct {
    uint64_t target; // zero denotes a detached numeric capture
    int owner, slot;
} JITDependency;

/* Before exit spills, paths use [MAX_SLOTS, METHOD_BASE) and captures
   use the remaining scratch slots. Neither survives an exit. */
_Static_assert(JIT_METHOD_BASE + JIT_MAX_CALLS <= JIT_MAX_SLOTS + JIT_MAX_STACK,
               "JIT capture scratch space too small");

typedef struct {
    int32_t budget, iterations;
    uint32_t direct_calls, inlined_calls, unboxed_args;
    uint32_t block_inlined_calls, object_calls, method_calls, intrinsic_calls;
    uint32_t string_ops, nested_reads;
    uint32_t string_inlined_calls, nested_inlined_calls, elided_allocations;
    int32_t saved_budget;
    JSValue materialized;
    void *caller; // direct child borrows the caller's guarded object fields
    JITSlot slots[JIT_MAX_SLOTS + JIT_MAX_STACK];
    /* Path data uses slots above the input range until exit spills. Keep
       borrowed references separate so they survive those spills. */
    void *refs[JIT_METHOD_BASE];
    uint32_t count[JIT_METHOD_BASE]; // dense count or string width flag
    int32_t length[JIT_METHOD_BASE];
    JITSlot fields[JIT_MAX_FIELDS]; // hoisted number or borrowed JSValue *
    JSObject *elements[JIT_MAX_CALLS];
    JSShape *shapes[JIT_MAX_CALLS];
    size_t link_offset;
    size_t path_offsets[JIT_MAX_PATHS];
    JSShape *walk_shape;
    size_t offsets[JIT_MAX_FIELDS];
} JITFrame;

typedef struct JITCode {
    void *entry;
    struct JITCode *children, *sibling;
    uint64_t *targets; // per-slot bytecode IDs for guarded call targets
    int common_arity; // -1 for sites with different argument counts
    int common_flags, method_count;
    JITMethod *methods;
    JITRecipe *recipes;
    int recipe_count;
    JITPath *paths;
    int path_count, end;
    int cursor; // one-based loop-carried object local, or zero
#ifdef CONFIG_JIT_TDZ_CURSOR
    bool tdz_cursor;
#endif
    bool callback, partial, inline_char_code, inline_slice, has_aux_guards;
    uint64_t walk_mask;
    int dependency_count;
    JITDependency *dependencies;
    uint8_t element_slots[JIT_MAX_CALLS];
    size_t bytes, mapped;
    int slot_count, slot[JIT_MAX_SLOTS];
    uint64_t float_misses, failed_widen, dead_inputs;
    JITType input[JIT_MAX_SLOTS];
    JITReceivers receivers;
    int field_count;
    JITField *fields; // tail storage after exits
    JITExit exits[];
} JITCode;

typedef struct {
    struct JITGraph *graph;
    JITCode *child;
    int argc, args[JIT_MAX_ARGS], fail_exit, numeric, flags;
} JITCall;

/* Values have one definition. A phi's incoming operand on edge P -> B
   is P.out.ids[phi.slot]. Header phis also take the incoming OSR frame. */
typedef struct {
    int op, lhs, rhs;
    int32_t imm;
    int last_use, location, exit_id;
    JITType type;
    double number;
} JITValue;

typedef struct {
    int depth;
    uint8_t pending_store; // field index + 1, committed on return or side exit
    uint64_t uninitialized; // temporal dead zone for block-scoped locals
    int ids[JIT_MAX_SLOTS + JIT_MAX_STACK];
} JITState;

typedef struct {
    JITExit info;
    JITState state;
    bool restore_budget;
} JITSnapshot;

typedef struct {
    int start, end; // absolute bytecode offsets
    int first, limit; // half-open SSA value range
    int successors, target[2]; // block index, or ~exit_id
    int condition, poll;
    bool invert, loop_header;
    uint64_t wide_phis, dead;
    JITState in, out;
} JITBlock;

typedef struct JITGraph {
    int slot_count, slot[JIT_MAX_SLOTS];
    JITType input[JIT_MAX_SLOTS];
    JITReceivers receivers;
    JSObject *objects[JIT_MAX_REFS]; // borrowed while building the graph
    JSRuntime *rt;
    JSContext *realm;
    struct JITGraph *parent;
    int ref_slots[JIT_MAX_SLOTS];
    uint64_t mutable_args;
    uint64_t assigned;
    uint64_t carried_int, entry_reads;
    int backedge_count;
    int cursor, cursor_kind;
#ifdef CONFIG_JIT_TDZ_CURSOR
    bool cursor_dead_in, tdz_cursor;
#endif
    bool child, writes_elements, allocation_failed, folded_truth;
    bool inline_char_code, inline_slice;
    bool virtual_parameter; // initializer indices borrowed from the caller
    JSObject *closure;
    int closure_owner, inline_depth;
    int dependency_count;
    JITDependency dependencies[JIT_MAX_CALLS];
    uint64_t walk_mask;
    int walk_exit;
    JITType result_type;
    uint64_t targets[JIT_MAX_SLOTS];
    int callback_count, direct_count, inline_count, common_arity;
    int common_flags, inline_blocks, block_inline_count, method_count, element_count;
    JITMethod methods[JIT_MAX_CALLS];
    JITRecipe recipes[JIT_MAX_CALLS];
    JITInitializer initializers[JIT_MAX_CALLS];
    int recipe_count, slice_count, virtual_argument_sites;
    JITPath paths[JIT_MAX_PATHS];
    int path_count;
    uint8_t element_slots[JIT_MAX_CALLS];
    JITCall calls[JIT_MAX_CALLS];
    int field_count;
    JITField fields[JIT_MAX_FIELDS];
    JSAtom wide_names[JIT_MAX_FIELDS];
    int wide_count;
    bool has_store;
    int block_count, value_count, exit_count;
    int header, end;
    bool function, partial, full, widen, has_float, has_array, has_typed, inner_loop;
    uint8_t leader[JIT_MAX_BYTES];
    uint8_t boundary[JIT_MAX_BYTES];
    int slot_at[JIT_MAX_BYTES];
    /* jit_value and jit_snapshot initialize each live entry on demand. */
    JITValue values[JIT_MAX_VALUES + 1]; // id 0 is invalid
    JITSnapshot exits[JIT_MAX_EXITS];
    JITBlock blocks[JIT_MAX_BLOCKS];
} JITGraph;

static void jit_reset_graph(JITGraph *g)
{
    memset(g, 0, offsetof(JITGraph, values) + sizeof(g->values[0]));
}

static int jit_find_slot(const JITGraph *g, int index)
{
    int i;
    for (i = 0; i < g->slot_count; i++)
        if (g->slot[i] == index)
            return i;
    return -1;
}

static int jit_slot(JITGraph *g, int index)
{
    int i = jit_find_slot(g, index);
    if (i >= 0)
        return i;
    if (g->slot_count == JIT_MAX_SLOTS)
        return -1;
    g->slot[g->slot_count] = index;
    return g->slot_count++;
}

static bool jit_is_branch(int op)
{
    return op == OP_goto || op == OP_goto16 || op == OP_goto8 ||
           op == OP_if_true || op == OP_if_false ||
           op == OP_if_true8 || op == OP_if_false8;
}

static bool jit_is_arg_store(int op)
{
    return (op >= OP_put_arg0 && op <= OP_set_arg3) ||
           op == OP_put_arg || op == OP_set_arg;
}

static int64_t jit_target(const uint8_t *bc, int pc)
{
    int size = short_opcode_info(bc[pc]).size;
    const uint8_t *p = bc + pc + 1;
    int32_t delta = size == 2 ? (int8_t)*p :
                    size == 3 ? (int16_t)get_u16(p) : (int32_t)get_u32(p);
    return (int64_t)pc + 1 + delta;
}

/* Decode the final short opcodes, collecting a compact map of referenced
   variables, not just the first N locals in the function. */
static bool jit_scan(JITGraph *g, const JSFunctionBytecode *b)
{
    const uint8_t *bc = b->byte_code_buf;
    int pc, i, last = -1;
    if (g->header < 0 || g->end <= g->header || g->end > b->byte_code_len ||
        g->end - g->header > JIT_MAX_BYTES)
        return false;
    g->leader[0] = 1;
    for (pc = g->header; pc < g->end;) {
        int op = bc[pc], off = pc - g->header, idx = -1;
        int size;
        if (op >= OP_COUNT)
            return false;
        size = short_opcode_info(op).size;
        if (!size || size > g->end - pc)
            return false;
        g->boundary[off] = 1;
        if (op == OP_put_array_el)
            g->writes_elements = true;
        if (jit_is_branch(op)) {
            int64_t dest = jit_target(bc, pc);
            if (dest < 0 || dest >= b->byte_code_len)
                return false;
            if (dest <= pc)
                g->backedge_count++;
            if (dest >= g->header && dest < g->end) {
                if (dest <= pc && dest != g->header)
                    g->inner_loop = true;
                g->leader[dest - g->header] |= dest <= pc ? 2 : 1;
            }
        }
        if (jit_is_branch(op) || op == OP_return || op == OP_return_undef ||
            op == OP_tail_call || op == OP_tail_call_method) {
            if (pc + size < g->end)
                g->leader[off + size] |= 1;
        }
        if (op >= OP_get_loc0 && op <= OP_set_loc3)
            idx = (op - OP_get_loc0) % 4;
        else if (op >= OP_get_arg0 && op <= OP_set_arg3)
            idx = JIT_ARG + (op - OP_get_arg0) % 4;
        else if (op >= OP_get_var_ref0 && op <= OP_get_var_ref3)
            idx = JIT_CLOSURE + op - OP_get_var_ref0;
        else if (op == OP_get_loc0_loc1) {
            if (b->var_count < 2 || jit_slot(g, 0) < 0 || jit_slot(g, 1) < 0)
                return false;
        } else {
            switch (op) {
            case OP_get_loc: case OP_put_loc: case OP_set_loc:
            case OP_get_loc_check: case OP_put_loc_check: case OP_set_loc_uninitialized:
                idx = get_u16(bc + pc + 1);
                break;
            case OP_get_arg: case OP_put_arg: case OP_set_arg:
                idx = JIT_ARG + get_u16(bc + pc + 1);
                break;
            case OP_get_var_ref: case OP_get_var_ref_check:
                idx = JIT_CLOSURE + get_u16(bc + pc + 1);
                break;
            case OP_get_var:
                if (pc > INT_MAX - JIT_GLOBAL)
                    return false;
                idx = JIT_GLOBAL + pc;
                break;
            case OP_get_loc8: case OP_put_loc8: case OP_set_loc8:
            case OP_inc_loc: case OP_dec_loc: case OP_add_loc:
                idx = bc[pc + 1];
                break;
            }
        }
        if (idx >= 0) {
            if (idx >= JIT_CLOSURE ? ((g->child && !g->closure) ||
                                     (idx < JIT_GLOBAL &&
                                      idx - JIT_CLOSURE >= b->closure_var_count)) :
                idx >= JIT_ARG ? idx - JIT_ARG >= b->arg_count : idx >= b->var_count)
                return false;
            g->slot_at[off] = jit_slot(g, idx);
            if (g->slot_at[off] < 0)
                return false;
            if ((op >= OP_put_loc0 && op <= OP_set_loc3) ||
                op == OP_put_loc || op == OP_set_loc || op == OP_put_loc_check ||
                op == OP_put_loc8 || op == OP_set_loc8)
                g->assigned |= UINT64_C(1) << g->slot_at[off];
            if (jit_is_arg_store(op)) {
                /* Only fresh activations without captured locals or mapped
                   arguments. Bound the extra private copy on the VM stack. */
                if (b->var_ref_count || b->arg_count > JIT_MAX_SLOTS)
                    return false;
                g->mutable_args |= UINT64_C(1) << g->slot_at[off];
            }
        }
        last = pc;
        pc += size;
    }
    if (!g->function && (!jit_is_branch(bc[last]) || jit_target(bc, last) != g->header))
        return false;
    for (i = 0; i < g->end - g->header; i++) {
        if (!g->leader[i])
            continue;
        if (!g->boundary[i] || g->block_count == JIT_MAX_BLOCKS)
            return false;
        if (g->block_count)
            g->blocks[g->block_count - 1].end = g->header + i;
        g->blocks[g->block_count++] = (JITBlock){
            .start = g->header + i, .loop_header = (g->leader[i] & 2) != 0,
        };
    }
    g->blocks[g->block_count - 1].end = g->end;
    return true;
}

static int jit_value(JITGraph *g, int op, int lhs, int rhs, int32_t imm,
                     JITType type, int exit_id)
{
    JITValue *v;
    int id;
    if (g->value_count == JIT_MAX_VALUES) {
        g->full = true;
        return 0;
    }
    id = ++g->value_count;
    v = &g->values[id];
    v->number = 0;
    v->location = 0;
    v->op = op;
    v->lhs = lhs;
    v->rhs = rhs;
    v->imm = imm;
    v->last_use = id;
    v->type = type;
    if (type == JIT_F64)
        g->has_float = true;
    v->exit_id = exit_id;
    if (lhs) g->values[lhs].last_use = id;
    if (rhs) g->values[rhs].last_use = id;
    return id;
}

static int jit_const(JITGraph *g, int32_t n)
{
    return jit_value(g, JIT_CONST, 0, 0, n, JIT_I32, -1);
}

static bool jit_writable_field(unsigned flags)
{
    return (flags & (JS_PROP_TMASK | JS_PROP_WRITABLE | JS_PROP_LENGTH)) ==
           JS_PROP_WRITABLE;
}

/* Called for the first observed layout and on a polymorphic miss. A
   descriptor lookup on an ordinary object does not invoke user code. */
static JSValue *jit_add_layout(JITField *f, JSObject *obj)
{
    JSShape *sh = obj->shape;
    JSShapeProperty *prop;
    JSProperty *value;
    JITLayout *layout;
    if (f->layout_count == JIT_MAX_LAYOUTS)
        return NULL;
    prop = find_own_property(&value, obj, f->atom);
    if (!prop || (prop->flags & JS_PROP_TMASK) ||
        (f->written && !jit_writable_field(prop->flags)) ||
        (f->string_source ? JS_VALUE_GET_TAG(value->u.value) != JS_TAG_STRING
                          : !JS_IsNumber(value->u.value)) ||
        (f->read && !f->fp && JS_VALUE_GET_TAG(value->u.value) != JS_TAG_INT))
        return NULL;
    layout = &f->layouts[f->layout_count++];
    layout->offset = prop - get_shape_prop(sh);
    layout->count = sh->prop_count;
    layout->hashed = sh->is_hashed;
    layout->hash = sh->is_hashed ? sh->hash : 0;
    layout->flags = prop->flags;
    return &value->u.value;
}

static int jit_field(JITGraph *g, int slot, JSAtom atom, int store)
{
    JSObject *obj = g->objects[slot];
    int string_source = store && g->values[store].type == JIT_REF ?
                        g->values[store].imm + 1 : 0;
    JITField *f;
    int i;

    for (i = 0; i < g->field_count; i++)
        if (g->fields[i].receiver == slot && g->fields[i].atom == atom)
            break;
    if (i == JIT_MAX_FIELDS || obj->class_id != JS_CLASS_OBJECT || obj->is_exotic)
        return -1;
    f = &g->fields[i];
    if (i == g->field_count) {
        JSValue *value;
        *f = (JITField){0};
        f->receiver = slot;
        f->atom = atom;
        f->string_source = string_source;
        value = jit_add_layout(f, obj);
        if (!value)
            return -1;
        f->fp = g->walk_mask || slot >= JIT_ELEMENT_BASE || JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(*value));
        for (int n = 0; n < g->wide_count; n++)
            if (atom == g->wide_names[n])
                f->fp = true;
        f->reload = g->walk_mask || slot >= JIT_ELEMENT_BASE;
        g->field_count++;
    }
    if (f->string_source != string_source)
        return -1;
    if (store) {
        if (!jit_writable_field(f->layouts[0].flags))
            return -1;
        f->written = g->has_store = true;
        if (g->values[store].type == JIT_F64)
            f->store_fp = true;
    } else {
        f->read = true;
    }
    return i;
}

/* Two parameters can point at the same object on any call. Reload all
   reads of a written name, including across backedges. A double store
   widens any integer load of that name on the next SSA pass. */
static void jit_finalize_fields(JITGraph *g)
{
    int i, j;
    if (!g->has_store)
        return;
    for (i = 0; i < g->field_count; i++) {
        JITField *store = &g->fields[i];
        if (!store->written)
            continue;
        /* Delayed string writes cannot invalidate a borrowed path or
           change a later read through an alias. Reject any such name. */
        if (store->string_source) {
            for (j = 0; j < g->path_count; j++)
                if (store->atom == g->paths[j].atom)
                    g->full = true;
        }
        for (j = 0; j < g->field_count; j++) {
            JITField *f = &g->fields[j];
            if (f->atom != store->atom)
                continue;
            f->reload = true;
            if (store->store_fp && f->read && !f->fp) {
                if (g->wide_count == JIT_MAX_FIELDS) {
                    g->full = true;
                    return;
                }
                g->wide_names[g->wide_count++] = f->atom;
                g->widen = true;
                break;
            }
        }
    }
}

static JITType jit_element_type(JSClassID cls)
{
    /* A uint32 read can exceed INT32_MAX. Use an exact double then. */
    if (cls == JS_CLASS_ARRAY || cls == JS_CLASS_FLOAT32_ARRAY ||
        cls == JS_CLASS_FLOAT64_ARRAY || cls == JS_CLASS_UINT32_ARRAY)
        return JIT_F64;
    return JIT_I32;
}

static void jit_use_state(JITGraph *g, const JITState *s)
{
    int i;
    for (i = 0; i < g->slot_count + s->depth; i++) {
        JITValue *v = &g->values[s->ids[i]];
        v->last_use = g->value_count + 1;
        if (!g->child && v->type == JIT_VIRTUAL) {
            JITInitializer *init = &g->initializers[v->imm];
            for (int j = 0; j < init->count; j++)
                g->values[init->inputs[j]].last_use = g->value_count + 1;
        }
    }
}

static int jit_snapshot(JITGraph *g, const JITState *s, int pc, JITExitKind kind)
{
    JITSnapshot *snap;
    int i;
    if (g->exit_count == JIT_MAX_EXITS) {
        g->full = true;
        return 0;
    }
    snap = &g->exits[g->exit_count];
    snap->state = *s;
    snap->restore_budget = false;
    memset(&snap->info, 0, sizeof(snap->info));
    snap->info.pc = pc;
    snap->info.kind = kind;
    snap->info.depth = s->depth;
    snap->info.uninitialized = s->uninitialized;
    snap->info.pending_store = s->pending_store;
    /* A virtual value has no machine location. Append its live inputs
       only at exits where the value escapes. All aliases share one object. */
    /* An inlined leaf restarts at the caller's pre-call snapshot. Its
       private temporaries never need a place in the caller's exit. */
    if (!g->child && g->recipe_count) {
        int first = kind == JIT_RETURN || kind == JIT_INVOKE ? g->slot_count : 0;
        for (i = first; i < g->slot_count + s->depth; i++) {
            JITValue *v = &g->values[s->ids[i]];
            if (v->type != JIT_VIRTUAL)
                continue;
            JITInitializer *init = &g->initializers[v->imm];
            if ((snap->info.recipe && snap->info.recipe != v->imm + 1) ||
                s->depth + init->count > JIT_MAX_STACK) {
                g->full = true;
                return 0;
            }
            snap->info.recipe = v->imm + 1;
            snap->info.extra = init->count;
            snap->state.depth = s->depth + init->count;
            memcpy(&snap->state.ids[g->slot_count + s->depth], init->inputs,
                   init->count * sizeof(int));
        }
    }
    for (i = 0; i < g->slot_count + snap->state.depth; i++) {
        JITValue *v = &g->values[snap->state.ids[i]];
        if (v->type == JIT_VIRTUAL)
            snap->info.restore[i] = JIT_SAVED_REF + JIT_MAX_REFS;
        else if (v->type == JIT_REF)
            snap->info.restore[i] = JIT_SAVED_REF + v->imm;
        else
            snap->info.restore[i] = v->type;
    }
    jit_use_state(g, &snap->state);
    return g->exit_count++;
}

/* Prove which incoming locals cannot be observed, including on a side
   exit to the interpreter. Analyse the entire function, even for OSR.
   Decline the optimisation for hidden control flow and captured frames. */
static no_inline void jit_local_liveness(JITGraph *g, const JSFunctionBytecode *b)
{
    const uint8_t *bc = b->byte_code_buf;
    int end = b->byte_code_len;
    uint16_t prev[JIT_MAX_BYTES + 1];
    uint64_t live[JIT_MAX_BYTES + 1], pair = 0, locals = 0;
#ifdef CONFIG_JIT_TDZ_CURSOR
    bool lexical = g->cursor && !g->function && !g->child && g->backedge_count == 1 &&
                   !g->inner_loop && !g->mutable_args && !g->walk_mask && !g->writes_elements;
#endif
    int8_t slots[JIT_MAX_BYTES];
    if (end > JIT_MAX_BYTES || b->var_ref_count || !g->assigned || !g->backedge_count)
        return;
    /* Use compact region slots even for locals numbered above 63. */
    for (int k = 0; k < g->slot_count; k++) {
        if (g->slot[k] < 2)
            pair |= UINT64_C(1) << k;
        if (g->slot[k] < JIT_ARG && g->input[k] != JIT_REF)
            locals |= UINT64_C(1) << k;
    }
    for (int pc = 0; pc < end;) {
        int op = bc[pc];
        const JSOpCode *info = &short_opcode_info(op);
        if (!info->size || pc + info->size > end || op == OP_eval || op == OP_apply_eval ||
            op == OP_make_loc_ref || op == OP_ret || info->fmt == OP_FMT_atom_label_u8 ||
            ((info->fmt == OP_FMT_label || info->fmt == OP_FMT_label_u16) && !jit_is_branch(op)))
            return;
#ifdef CONFIG_JIT_TDZ_CURSOR
        if (op == OP_special_object && bc[pc + 1] == OP_SPECIAL_OBJECT_MAPPED_ARGUMENTS)
            lexical = false;
#endif
        int local = -1;
        if (op >= OP_get_loc0 && op <= OP_set_loc3)
            local = (op - OP_get_loc0) % 4;
        else if (info->fmt == OP_FMT_loc8)
            local = bc[pc + 1];
        else if (info->fmt == OP_FMT_loc)
            local = get_u16(bc + pc + 1);
        slots[pc] = local < 0 ? -1 : jit_find_slot(g, local);
        prev[pc + info->size] = pc;
        pc += info->size;
    }
    memset(live, 0, (end + 1) * sizeof(*live));
    for (int pass = 0; pass <= JIT_MAX_BLOCKS; pass++) {
        bool changed = false;
        for (int next = end; next > 0; next = prev[next]) {
            int pc = prev[next], op = bc[pc];
            const JSOpCode *info = &short_opcode_info(op);
            uint64_t mask = live[next];
            int slot = slots[pc];
            if (jit_is_branch(op)) {
                int64_t target = jit_target(bc, pc);
                if (target < 0 || target >= end)
                    return;
                mask = live[target] | (info->n_pop ? mask : 0);
            } else if (op == OP_get_loc0_loc1) {
                mask |= pair;
            }
            if (slot >= 0) {
                uint64_t bit = UINT64_C(1) << slot;
                if (op == OP_set_loc_uninitialized || op == OP_put_loc || op == OP_set_loc ||
                    op == OP_put_loc8 || op == OP_set_loc8 ||
                    (op >= OP_put_loc0 && op <= OP_set_loc3))
                    mask &= ~bit;
                else
                    mask |= bit;
            }
            changed |= live[pc] != mask;
            live[pc] = mask;
        }
        if (!changed) {
#ifdef CONFIG_JIT_TDZ_CURSOR
            /* Dead as a value, still owned by the VM. Never add a reference
               to block->dead: it needs a real phi and exit restoration. */
            if (lexical && !(live[g->header] & (UINT64_C(1) << (g->cursor - 1))))
                g->cursor_dead_in = true;
#endif
            for (int i = 0; i < g->block_count; i++) {
                JITBlock *block = &g->blocks[i];
                block->dead = locals & ~live[block->start];
            }
            return;
        }
    }
}

/* A guarded ordinary object is always truthy. Only canonicalize operands
   consumed immediately by a test, never a value retained by && or ||. */
static bool jit_known_truth(const JITGraph *g, const JITValue *v)
{
    return v->type == JIT_UNDEF ||
           (v->type == JIT_REF && v->imm < JIT_METHOD_BASE &&
            g->receivers.classes[v->imm] == JS_CLASS_OBJECT && g->cursor != v->imm + 1);
}

static bool jit_merge(JITGraph *g, int block, int first_op)
{
    JITState *in = &g->blocks[block].in;
    int i, j, k;
    bool first = true;
    if (block == 0) {
        for (i = 0; i < g->slot_count; i++)
            in->ids[i] = jit_value(g, JIT_PHI, 0, 0, i, g->input[i], -1);
        return true;
    }
    /* Merge forward inputs first, then validate backedges in jit_edge. */
    uint64_t dead = g->blocks[block].dead;
    bool test = !g->child && jit_is_branch(first_op) && short_opcode_info(first_op).n_pop;
    for (i = 0; i < block; i++) {
        JITBlock *pred = &g->blocks[i];
        for (j = 0; j < pred->successors; j++) {
            if (pred->target[j] != block)
                continue;
            if (first) {
                *in = pred->out;
                in->uninitialized &= ~dead;
                for (k = 0; k < g->slot_count; k++)
                    if (dead & (UINT64_C(1) << k))
                        in->ids[k] = k + 1;
                first = false;
                continue;
            }
            if (in->depth != pred->out.depth || in->uninitialized != (pred->out.uninitialized & ~dead) ||
                in->pending_store != pred->out.pending_store)
                return false;
            for (k = 0; k < g->slot_count + in->depth; k++) {
                if (k < g->slot_count && (dead & (UINT64_C(1) << k)))
                    continue;
                int a = in->ids[k], b = pred->out.ids[k];
                JITType ta = g->values[a].type, tb = g->values[b].type;
                /* Merging a fresh undefined with the initial definition
                   would lose the previous iteration's value on an exit. */
                if (a != b && ta == JIT_UNDEF && tb == JIT_UNDEF && k < g->slot_count)
                    g->entry_reads |= UINT64_C(1) << k;
                if (a == b || (ta == JIT_UNDEF && tb == JIT_UNDEF))
                    continue;
                if (test && k == g->slot_count + in->depth - 1 && in->depth) {
                    if (ta == JIT_BOOL || jit_known_truth(g, &g->values[a]))
                        ta = JIT_I32;
                    if (tb == JIT_BOOL || jit_known_truth(g, &g->values[b]))
                        tb = JIT_I32;
                }
                if (ta == JIT_REF || tb == JIT_REF || ta == JIT_VIRTUAL || tb == JIT_VIRTUAL ||
                    ta == JIT_UNDEF || tb == JIT_UNDEF ||
                    (ta == JIT_BOOL) != (tb == JIT_BOOL))
                    return false;
                if (a < g->blocks[block].first)
                    in->ids[k] = jit_value(g, JIT_PHI, 0, 0, k, ta, -1);
                if (tb == JIT_F64) {
                    g->values[in->ids[k]].type = JIT_F64;
                    g->has_float = true;
                }
            }
        }
    }
    if (first)
        return false;
    /* The backward predecessors have not been built yet. Give every
       mutable numeric/boolean slot at a loop header its own definition. */
    JITBlock *header = &g->blocks[block];
    if (header->loop_header) {
        if (in->depth)
            return false;
        for (k = 0; k < g->slot_count; k++) {
            int id = in->ids[k];
            JITType t = g->values[id].type;
            if ((dead & (UINT64_C(1) << k)) ||
                (g->slot[k] >= JIT_ARG && !(g->mutable_args & (UINT64_C(1) << k))) ||
                t == JIT_UNDEF || t == JIT_REF || t == JIT_VIRTUAL)
                continue;
            if (header->wide_phis & (UINT64_C(1) << k)) {
                t = JIT_F64;
                g->has_float = true;
            }
            if (id < header->first)
                in->ids[k] = jit_value(g, JIT_PHI, 0, 0, k, t, -1);
            else
                g->values[id].type = t;
        }
    }
    return true;
}

static bool jit_edge(JITGraph *g, JITBlock *block, int dest)
{
    int i, *target = &block->target[block->successors++];
    if (dest < g->header || dest >= g->end) {
        if (g->function && !g->partial)
            return false;
        *target = ~jit_snapshot(g, &block->out, dest, JIT_LEAVE);
        return true;
    }
    for (i = 0; i < g->block_count; i++) {
        if (g->blocks[i].start == dest) {
            if (dest <= block->start) {
                JITBlock *header = &g->blocks[i];
                int j;
                if (header != block && !header->successors)
                    return false; // no forward entry state for this header
                if (block->out.depth || ((block->out.uninitialized ^ header->in.uninitialized) & ~header->dead))
                    return false;
                for (j = 0; j < g->slot_count; j++) {
                    if (header->dead & (UINT64_C(1) << j))
                        continue;
                    JITType from = g->values[block->out.ids[j]].type;
                    JITType to = g->values[header->in.ids[j]].type;
                    if (from == JIT_VIRTUAL || to == JIT_VIRTUAL)
                        return false;
                    if (from == JIT_REF && block->out.ids[j] != header->in.ids[j] &&
                        !(i == 0 && (g->walk_mask & (UINT64_C(1) << j)) &&
                          g->values[block->out.ids[j]].op == JIT_PATH) &&
                        !(i == 0 && g->cursor == j + 1 &&
                          g->values[block->out.ids[j]].op == g->cursor_kind))
                        return false;
                    /* A scratch local assigned on every iteration can keep
                       the entry undefined phi for recovery only. Restrict
                       this to a single backedge to the function entry. */
                    if (from == JIT_I32 && to == JIT_UNDEF && i == 0 &&
                        g->function && !g->child && g->backedge_count == 1 &&
                        g->slot[j] < JIT_ARG) {
                        g->carried_int |= UINT64_C(1) << j;
                        continue;
                    }
                    if (from != to && (!jit_numeric(from) || !jit_numeric(to)))
                        return false;
                    if (to == JIT_I32 && from == JIT_F64) {
                        if (i == 0)
                            g->input[j] = JIT_F64;
                        else
                            header->wide_phis |= UINT64_C(1) << j;
                        g->widen = true;
                    }
                }
            }
            *target = i;
            return true;
        }
    }
    return false;
}

/* A link traversal uses the entry shape at each step. An array traversal
   validates each element independently, so its previous element may only
   be carried for recovery or identity, never used as a layout witness. */
static bool jit_cursor_kind(JITGraph *g, int kind)
{
    if (g->cursor_kind && g->cursor_kind != kind)
        return false;
    g->cursor_kind = kind;
    return true;
}

static bool jit_assign_local(JITGraph *g, JITState *s, int slot, int id, int op)
{
    if (g->walk_mask & (UINT64_C(1) << slot)) {
        if (g->values[id].op != JIT_PATH ||
            g->receivers.classes[g->values[id].imm] != JS_CLASS_OBJECT)
            return false;
        s->ids[slot] = id;
        return true;
    }
    if (g->cursor == slot + 1 &&
        (g->values[id].op == JIT_LINK || g->values[id].op == JIT_ELEMENT)) {
#ifdef CONFIG_JIT_TDZ_CURSOR
        if (g->tdz_cursor) {
            uint64_t bit = UINT64_C(1) << slot;
            /* Only a declaration can initialize the binding. A checked
               assignment in the TDZ must still throw in the interpreter. */
            if (!(s->uninitialized & bit) || g->values[id].op != JIT_ELEMENT ||
                !(op == OP_put_loc || op == OP_put_loc8 || (op >= OP_put_loc0 && op <= OP_put_loc3)))
                return false;
            s->uninitialized &= ~bit;
        }
#endif
        if (!jit_cursor_kind(g, g->values[id].op))
            return false;
        s->ids[slot] = id;
        return true;
    }
    if ((!g->function && !jit_numeric(g->values[id].type) &&
         g->values[id].type != JIT_BOOL) ||
        (g->values[id].type == JIT_REF &&
         g->values[id].imm >= JIT_METHOD_BASE) || g->input[slot] == JIT_REF ||
        (op == OP_put_loc_check && (s->uninitialized & (UINT64_C(1) << slot))))
        return false;
    s->uninitialized &= ~(UINT64_C(1) << slot);
    s->ids[slot] = id;
    return true;
}

#include "calls.inc"

/* A child always restarts at the caller's call opcode. Only a top-level
   region has an interpreter frame to receive a mid-function snapshot. */
static bool jit_stop(JITGraph *g, JITBlock *block, int pc)
{
    if (g->child || g->full || pc == g->header)
        return false;
    g->partial = true;
    block->limit = g->value_count + 1;
    block->successors = 1;
    block->target[0] = ~jit_snapshot(g, &block->out, pc, JIT_LEAVE);
    return !g->full;
}

/* The first dense value supplies a candidate layout only. Every object
   loaded from the array still needs its own shape and numeric tag guards.
   Reject array stores anywhere in the graph to keep borrowed values rooted. */
static JSObject *jit_array_sample(JSObject *a)
{
    if (a->class_id != JS_CLASS_ARRAY || !a->fast_array || !a->u.array.count)
        return NULL;
    JSValue item = a->u.array.u.values[0];
    if (!JS_IsObject(item))
        return NULL;
    JSObject *p = JS_VALUE_GET_OBJ(item);
    return p->class_id == JS_CLASS_OBJECT && !p->is_exotic ? p : NULL;
}

/* Entry phis occupy the first slot_count value IDs. An initial
   undefined that can be read by native code must not carry a number. */
static int jit_load_local(JITGraph *g, JITState *s, int slot)
{
    if (s->ids[slot] == slot + 1)
        g->entry_reads |= UINT64_C(1) << slot;
    return s->ids[slot];
}

/* Widen the receiver guard only for inputs consumed exclusively by
   presence probes. Even a stack shuffle or method lookup disqualifies
   the input. Snapshots recover the original object, never its target. */
static void jit_require_class(JITGraph *g, const int *args, int count)
{
    for (int i = 0; i < count; i++) {
        JITValue *v = &g->values[args[i]];
        if (v->type == JIT_REF && v->imm < JIT_MAX_SLOTS)
            g->receivers.probe_mask &= ~(UINT64_C(1) << v->imm);
    }
}

/* Abstractly execute a basic block. Stack shuffles and assignments just
   rename SSA values. Guards are attached to the pre-instruction state. */
static bool jit_build_block(JITGraph *g, int index, const JSFunctionBytecode *b)
{
    const uint8_t *bc = b->byte_code_buf;
    JITBlock *block = &g->blocks[index];
    JITState *s = &block->out;
    int *stack = s->ids + g->slot_count;
    int pc, dest = block->end;
    block->first = g->value_count + 1;
    block->poll = -1;
    if (!jit_merge(g, index, bc[block->start]))
        return false;
    /* All destinations of parallel phi moves must coexist, even when a
       subsequent assignment kills one before its first explicit use. */
    jit_use_state(g, &block->in);
    *s = block->in;
    if (index == 0 && g->walk_mask)
        g->walk_exit = jit_snapshot(g, s, g->header, JIT_LINK_MISS);
    for (pc = block->start; pc < block->end; pc += short_opcode_info(bc[pc]).size) {
        int op = bc[pc], slot = g->slot_at[pc - g->header];
        const JSOpCode *info = &short_opcode_info(op);
        int d = s->depth, next = d - info->n_pop + info->n_push;
        int a, rhs, id, exit_id = -1;
        JITType type;
        if (g->full || d < info->n_pop || next > JIT_MAX_STACK || next > b->stack_size)
            return false;

        /* Calls have a variable pop count, including the arguments. */
        if (op != OP_in && op != OP_call_method && op != OP_tail_call_method)
            jit_require_class(g, stack + d - info->n_pop, info->n_pop);
        if (op >= OP_push_minus1 && op <= OP_push_7) {
            stack[d] = jit_const(g, op - OP_push_0);
        } else if (op >= OP_get_loc0 && op <= OP_get_loc3) {
            if (s->uninitialized & (UINT64_C(1) << slot))
                return false;
            stack[d] = jit_load_local(g, s, slot);
        } else if (op == OP_typeof && pc + 7 <= block->end &&
                   bc[pc + 1] == OP_push_atom_value && get_u32(bc + pc + 2) == JS_ATOM_number &&
                   (bc[pc + 6] == OP_strict_eq || bc[pc + 6] == OP_strict_neq) &&
                   jit_numeric(g->values[stack[d - 1]].type)) {
            /* Nothing can observe the transient string between these
               three instructions. The tag is guarded at the load. */
            stack[d - 1] = jit_value(g, JIT_CONST, 0, 0, bc[pc + 6] == OP_strict_eq, JIT_BOOL, -1);
            pc += 6;
        } else if ((op >= OP_get_arg0 && op <= OP_get_arg3) ||
                   (op >= OP_get_var_ref0 && op <= OP_get_var_ref3) ||
                   op == OP_get_var_ref || op == OP_get_var_ref_check || op == OP_get_var) {
            if (g->input[slot] == JIT_UNDEF && !(g->receivers.undefined_args & (UINT64_C(1) << slot)))
                return jit_stop(g, block, pc);
            /* OSR can call a host function through the ordinary VM ABI.
               Entry graphs still stop before bare C function loads. */
            int after = pc + info->size;
            if ((g->function || g->child) && g->receivers.classes[slot] == JS_CLASS_C_FUNCTION &&
                (after >= block->end || (bc[after] != OP_get_field2 && bc[after] != OP_get_field)))
                return jit_stop(g, block, pc);
            stack[d] = s->ids[slot];
        } else if (jit_is_arg_store(op)) {
            if (g->walk_mask) {
                if (!jit_assign_local(g, s, slot, stack[d - 1], op))
                    return false;
            } else if (!jit_numeric(g->values[stack[d - 1]].type)) {
                return false;
            } else {
                s->ids[slot] = stack[d - 1];
            }
        } else if (op >= OP_put_loc0 && op <= OP_set_loc3) {
            if (!jit_assign_local(g, s, slot, stack[d - 1], op))
                return false;
        } else if (jit_is_branch(op)) {
            dest = (int)jit_target(bc, pc);
            if (info->n_pop) {
                int cond = stack[d - 1];
                JITValue *test = &g->values[cond];
                if (!g->child && test->type == JIT_REF && test->imm < JIT_METHOD_BASE &&
                    g->receivers.classes[test->imm] == JS_CLASS_OBJECT &&
                    (test->imm + 1 != g->cursor || jit_cursor_kind(g, JIT_LINK)))
                    g->folded_truth = true, cond = jit_const(g, 1);
                else if (test->type == JIT_UNDEF)
                    cond = jit_const(g, 0);
                else if (test->type == JIT_REF || test->type == JIT_VIRTUAL)
                    return jit_stop(g, block, pc);
                block->condition = cond;
                block->invert = op == OP_if_false || op == OP_if_false8;
            }
            block->poll = jit_snapshot(g, s, pc, JIT_POLL);
        } else {
            switch (op) {
            case OP_call0: case OP_call1: case OP_call2: case OP_call3:
            case OP_call: case OP_tail_call: case OP_call_method: case OP_tail_call_method: {
                bool method = op == OP_call_method || op == OP_tail_call_method;
                bool tail = op == OP_tail_call || op == OP_tail_call_method;
                int argc = method || op == OP_call || op == OP_tail_call ?
                           get_u16(bc + pc + 1) : op - OP_call0;
                next = d - argc - method;
                if (next < 1 ||
                    (tail && (!g->function || next != 1)))
                    return false;
                if (argc > JIT_MAX_ARGS || g->cursor)
                    return jit_stop(g, block, pc);
                int before = g->value_count;
                id = jit_build_call(g, b, s, pc, argc, method);
                if (!id && !method && !tail && g->value_count == before)
                    id = jit_build_callback(g, s, pc, argc,
                        pc + info->size < block->end && bc[pc + info->size] == OP_drop);
                if (!id) {
                    if (g->value_count != before)
                        return false;
                    /* A terminal runtime call needs no continuation in
                       native code. Commit the argument expressions, then
                       invoke the target with the complete VM frame. */
                    if (tail && !g->child && before > g->slot_count &&
                        g->values[stack[d - argc - 1]].type == JIT_REF) {
                        g->partial = true;
                        block->limit = before + 1;
                        block->successors = 1;
                        block->target[0] = ~jit_snapshot(g, s, pc, JIT_INVOKE);
                        return !g->full;
                    }
                    return jit_stop(g, block, pc);
                }
                if (g->values[id].op != JIT_HAS)
                    jit_require_class(g, stack + next - 1, d - next + 1);
                stack[next - 1] = id;
                if (!tail)
                    break;
                s->depth = next;
                goto native_return;
            }
            case OP_return: case OP_return_undef:
                if (!g->function)
                    return jit_stop(g, block, pc);
                if (d != info->n_pop)
                    return false;
            native_return:
                /* A native return only needs to materialize its result.
                   The original entry locals are still JS_UNDEFINED. */
                block->limit = g->value_count + 1;
                block->successors = 1;
                block->target[0] = ~jit_snapshot(g, s, pc + info->size, JIT_RETURN);
                return !g->full;
            case OP_in:
                id = jit_has(g, s, pc, stack[d - 1], stack[d - 2], 0);
                if (!id)
                    return jit_stop(g, block, pc);
                stack[next - 1] = id;
                break;
            case OP_object:
                if (g->virtual_parameter || g->cursor || g->walk_mask ||
                    g->recipe_count == JIT_MAX_CALLS)
                    return jit_stop(g, block, pc);
                id = g->recipe_count++;
                g->recipes[id] = (JITRecipe){0};
                g->initializers[id] = (JITInitializer){ .block = index };
                stack[d] = jit_value(g, JIT_CONST, 0, 0, id, JIT_VIRTUAL, -1);
                break;
            case OP_define_field: {
                a = stack[d - 2];
                rhs = stack[d - 1];
                if (g->virtual_parameter || g->values[a].type != JIT_VIRTUAL ||
                    g->values[rhs].type == JIT_VIRTUAL)
                    return jit_stop(g, block, pc);
                id = g->values[a].imm;
                JITInitializer *init = &g->initializers[id];
                if (init->block != index || init->count == JIT_MAX_INITIALIZERS ||
                    g->recipes[id].source)
                    return jit_stop(g, block, pc);
                g->recipes[id].names[init->count] = get_u32(bc + pc + 1);
                init->inputs[init->count++] = rhs;
                break;
            }
            case OP_undefined:
                stack[d] = jit_value(g, JIT_CONST, 0, 0, 0, JIT_UNDEF, -1);
                break;
            case OP_push_true: case OP_push_false:
                stack[d] = jit_value(g, JIT_CONST, 0, 0, op == OP_push_true, JIT_BOOL, -1);
                break;
            case OP_nop: case OP_drop:
                break;
            case OP_dup:
                stack[d] = stack[d - 1];
                break;
            case OP_dup1:
                stack[d] = stack[d - 1];
                stack[d - 1] = stack[d - 2];
                break;
            case OP_dup2:
                stack[d] = stack[d - 2];
                stack[d + 1] = stack[d - 1];
                break;
            case OP_nip:
                stack[d - 2] = stack[d - 1];
                break;
            case OP_swap:
                a = stack[d - 2];
                stack[d - 2] = stack[d - 1];
                stack[d - 1] = a;
                break;
            case OP_insert2: case OP_insert3: case OP_insert4: {
                int base = d - info->n_pop;
                a = stack[d - 1];
                memmove(stack + base + 1, stack + base, info->n_pop * sizeof(*stack));
                stack[base] = a;
                break;
            }
            case OP_perm3: case OP_perm4: {
                int base = d - info->n_pop;
                a = stack[d - 2];
                memmove(stack + base + 1, stack + base, (info->n_pop - 2) * sizeof(*stack));
                stack[base] = a;
                break;
            }
            case OP_push_i8: case OP_push_i16: case OP_push_i32:
                stack[d] = jit_const(g, op == OP_push_i8 ? (int8_t)bc[pc + 1] :
                    op == OP_push_i16 ? (int16_t)get_u16(bc + pc + 1) :
                    (int32_t)get_u32(bc + pc + 1));
                break;
            case OP_push_const8: case OP_push_const: {
                uint32_t index = op == OP_push_const8 ? bc[pc + 1] : get_u32(bc + pc + 1);
                JSValue val;
                if (index >= (uint32_t)b->cpool_count)
                    return false;
                val = b->cpool[index];
                if (JS_VALUE_GET_TAG(val) == JS_TAG_INT) {
                    stack[d] = jit_const(g, JS_VALUE_GET_INT(val));
                } else if (JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(val))) {
                    id = jit_value(g, JIT_CONST, 0, 0, 0, JIT_F64, -1);
                    g->values[id].number = JS_VALUE_GET_FLOAT64(val);
                    stack[d] = id;
                } else {
                    return false;
                }
                break;
            }
            case OP_get_field: case OP_get_field2: case OP_get_length: {
                JSClassID cls;
                JSAtom atom = op == OP_get_length ? JS_ATOM_length : get_u32(bc + pc + 1);
                a = stack[d - 1];
                if (g->values[a].type == JIT_VIRTUAL) {
                    int n = g->values[a].imm;
                    if (g->virtual_parameter)
                        n = g->ref_slots[n];
                    const JITGraph *owner = g->virtual_parameter ? g->parent : g;
                    const JITRecipe *recipe = &owner->recipes[n];
                    JITInitializer *init = &g->initializers[n];
                    if (recipe->source) {
                        if (atom != JS_ATOM_length)
                            return jit_stop(g, block, pc);
                        id = jit_value(g, OP_sub, init->inputs[1], init->inputs[0], 0, JIT_I32, -1);
                    } else {
                        int k = init->count;
                        while (k && recipe->names[k - 1] != atom)
                            k--;
                        if (!k)
                            return jit_stop(g, block, pc);
                        id = init->inputs[k - 1];
                    }
                    stack[next - 1] = id;
                    break;
                }
                if (g->values[a].type != JIT_REF)
                    return jit_stop(g, block, pc);
                slot = g->values[a].imm;
                cls = g->receivers.classes[slot];
                if (g->cursor == slot + 1 && !jit_cursor_kind(g, JIT_LINK))
                    return false;
                if (g->values[a].op == JIT_LINK)
                    return jit_stop(g, block, pc);
                if (g->values[a].op == JIT_METHOD || cls == JS_CLASS_BYTECODE_FUNCTION ||
                    cls == JS_CLASS_PROXY)
                    return jit_stop(g, block, pc);
                if (!g->cursor && !g->walk_mask &&
                    (cls == JS_CLASS_OBJECT || cls == JS_CLASS_STRING || cls == JS_CLASS_C_FUNCTION) &&
                    op == OP_get_field2 && (id = jit_method_ref(g, slot, atom)) != 0) {
                    stack[next - 1] = id;
                } else if (cls == JS_CLASS_STRING) {
                    if (atom != JS_ATOM_length)
                        return jit_stop(g, block, pc);
                    stack[next - 1] = jit_value(g, JIT_STRING_LENGTH, 0, 0, slot, JIT_I32, -1);
                } else if (cls == JS_CLASS_C_FUNCTION) {
                    if (g->child || g->cursor || g->walk_mask || !(id = jit_path_ref(g, slot, atom)))
                        return jit_stop(g, block, pc);
                    stack[next - 1] = id;
                } else if (cls == JS_CLASS_OBJECT) {
                    /* Eliminate the object parameter itself. Reads share
                       the caller's layout guards and alias analysis. */
                    JITGraph *owner = jit_owner_graph(g);
                    int field = jit_field(owner, jit_owner_slot(g, slot), atom, 0);
                    if (field < 0) {
                        if (g->cursor == slot + 1)
                            exit_id = jit_snapshot(g, s, pc, JIT_LINK_MISS);
                        id = jit_path_ref(g, slot, atom);
                        if (!id)
                            return jit_stop(g, block, pc);
                        if (g->cursor == slot + 1) {
                            int path = g->values[id].imm;
                            if (path != JIT_PATH_BASE || g->receivers.classes[path] != JS_CLASS_OBJECT)
                                return false;
                            g->values[id].op = JIT_LINK;
                            g->values[id].exit_id = exit_id;
                        }
                        stack[next - 1] = id;
                        break;
                    }
                    if (g->cursor == slot + 1) {
                        exit_id = jit_snapshot(g, s, pc, JIT_LINK_MISS);
                        stack[next - 1] = jit_value(g, JIT_CURSOR_FIELD, 0, 0, field,
                                                    JIT_F64, exit_id);
                        break;
                    }
                    type = owner->fields[field].fp ? JIT_F64 : JIT_I32;
                    stack[next - 1] = jit_value(g, JIT_FIELD, 0, 0, field, type, -1);
                } else {
                    if (atom != JS_ATOM_length)
                        return jit_stop(g, block, pc);
                    if (cls == JS_CLASS_ARRAY) {
                        g->has_array = true;
                    } else {
                        /* The builtin length getter normally enters JS_CallInternal. */
                        g->has_typed = true;
                        g->receivers.length_mask |= UINT64_C(1) << slot;
                        exit_id = jit_snapshot(g, s, pc, JIT_POLL);
                    }
                    stack[next - 1] = jit_value(g, OP_get_length, 0, 0, slot, JIT_I32, exit_id);
                }
                break;
            }
            case OP_put_field: {
                JSAtom atom = get_u32(bc + pc + 1);
                int field;
                a = stack[d - 2];
                rhs = stack[d - 1];
                if (g->child || g->cursor || g->walk_mask || g->values[a].type != JIT_REF ||
                    g->values[a].imm >= JIT_METHOD_BASE ||
                    g->receivers.classes[g->values[a].imm] != JS_CLASS_OBJECT)
                    return jit_stop(g, block, pc);
                if (!jit_numeric(g->values[rhs].type)) {
                    /* A flat string replacing a flat string needs refcount
                       updates but no JS callback. Defer one such write in
                       acyclic code until the next exit, including a poll. */
                    JITValue *v = &g->values[rhs];
                    if (v->type != JIT_REF || v->imm >= g->slot_count ||
                        g->receivers.classes[v->imm] != JS_CLASS_STRING ||
                        g->backedge_count || s->pending_store)
                        return jit_stop(g, block, pc);
                    field = jit_field(g, g->values[a].imm, atom, rhs);
                    if (field < 0)
                        return jit_stop(g, block, pc);
                    s->pending_store = field + 1;
                    break;
                }
                field = jit_field(g, g->values[a].imm, atom, rhs);
                if (field < 0)
                    return false;
                jit_value(g, op, 0, rhs, field, JIT_I32, -1);
                break;
            }
            case OP_to_propkey2: // No conversion for int keys on a known Array.
            case OP_get_array_el: case OP_get_array_el2: case OP_put_array_el: {
                int base = d - info->n_pop;
                JITValue *obj = &g->values[stack[base]];
                a = stack[base + 1];
                if (obj->type != JIT_REF || g->values[a].type != JIT_I32)
                    return false;
                slot = obj->imm;
                JSClassID cls = g->receivers.classes[slot];
                if (slot >= JIT_METHOD_BASE || cls == JS_CLASS_OBJECT ||
                    cls == JS_CLASS_STRING || cls == JS_CLASS_BYTECODE_FUNCTION ||
                    cls == JS_CLASS_C_FUNCTION || cls == JS_CLASS_PROXY)
                    return jit_stop(g, block, pc);
                if (op == OP_to_propkey2)
                    break;
                if (cls == JS_CLASS_ARRAY) {
                    g->has_array = true;
                    exit_id = jit_snapshot(g, s, pc, JIT_ARRAY_MISS);
                } else {
                    g->has_typed = true;
                    exit_id = jit_snapshot(g, s, pc, JIT_TYPED_MISS);
                }
                if (op == OP_put_array_el) {
                    rhs = stack[d - 1];
                    if (!jit_numeric(g->values[rhs].type))
                        return false;
                    if (cls != JS_CLASS_ARRAY)
                        g->receivers.write_mask |= UINT64_C(1) << slot;
                    jit_value(g, op, a, rhs, slot, JIT_I32, exit_id);
                } else if (cls == JS_CLASS_ARRAY && !g->writes_elements &&
                           jit_array_sample(g->objects[slot])) {
                    if (g->element_count == JIT_MAX_CALLS)
                        return false;
                    int ref = JIT_ELEMENT_BASE + g->element_count;
                    g->element_slots[g->element_count++] = slot;
                    g->receivers.classes[ref] = JS_CLASS_OBJECT;
                    g->objects[ref] = jit_array_sample(g->objects[slot]);
                    stack[next - 1] = jit_value(g, JIT_ELEMENT, a, 0, ref, JIT_REF, exit_id);
                } else {
                    stack[next - 1] = jit_value(g, op, a, 0, slot, jit_element_type(cls), exit_id);
                }
                break;
            }
            case OP_set_loc_uninitialized:
                /* Preserve the TDZ on exits during initialization. */
                if (g->input[slot] == JIT_REF) {
#ifdef CONFIG_JIT_TDZ_CURSOR
                    if (!g->cursor_dead_in || g->cursor != slot + 1 || g->tdz_cursor ||
                        s->ids[slot] != slot + 1 || g->cursor_kind)
                        return false;
                    g->tdz_cursor = true;
#else
                    return false;
#endif
                }
                s->uninitialized |= UINT64_C(1) << slot;
                break;
            case OP_get_loc0_loc1:
                a = jit_slot(g, 0);
                rhs = jit_slot(g, 1);
                if (s->uninitialized & ((UINT64_C(1) << a) | (UINT64_C(1) << rhs)))
                    return false;
                stack[d] = jit_load_local(g, s, a);
                stack[d + 1] = jit_load_local(g, s, rhs);
                break;
            case OP_get_loc: case OP_get_loc8: case OP_get_loc_check:
            case OP_get_arg:
                if (op == OP_get_arg && g->input[slot] == JIT_UNDEF &&
                    !(g->receivers.undefined_args & (UINT64_C(1) << slot)))
                    return jit_stop(g, block, pc);
                if (s->uninitialized & (UINT64_C(1) << slot))
                    return false;
                stack[d] = jit_load_local(g, s, slot);
                break;
            case OP_put_loc: case OP_put_loc8: case OP_put_loc_check:
            case OP_set_loc: case OP_set_loc8:
                if (!jit_assign_local(g, s, slot, stack[d - 1], op))
                    return false;
                break;
            case OP_inc_loc: case OP_dec_loc: case OP_add_loc:
                if (s->uninitialized & (UINT64_C(1) << slot))
                    return false;
                rhs = op == OP_add_loc ? stack[d - 1] : jit_const(g, 1);
                a = s->ids[slot];
                if (!jit_numeric(g->values[rhs].type) || !jit_numeric(g->values[a].type))
                    return false;
                type = g->values[a].type == JIT_F64 || g->values[rhs].type == JIT_F64
                       ? JIT_F64 : JIT_I32;
                if (type == JIT_I32)
                    exit_id = jit_snapshot(g, s, pc, JIT_OVERFLOW);
                s->ids[slot] = jit_value(g, op == OP_dec_loc ? OP_sub : OP_add,
                                         a, rhs, 0, type, exit_id);
                break;
            case OP_plus: case OP_neg: case OP_not: case OP_lnot:
            case OP_inc: case OP_dec: case OP_post_inc: case OP_post_dec:
                a = stack[d - 1];
                type = g->values[a].type;
                if (op == OP_lnot && !g->child && jit_known_truth(g, &g->values[a])) {
                    stack[d - 1] = jit_value(g, JIT_CONST, 0, 0, type == JIT_UNDEF, JIT_BOOL, -1);
                    break;
                }
                if (type == JIT_REF || type == JIT_UNDEF || type == JIT_VIRTUAL)
                    return false;
                if (op == OP_lnot) {
                    rhs = jit_const(g, 0);
                    stack[d - 1] = jit_value(g, op, a, rhs, 0, JIT_BOOL, -1);
                    break;
                }
                if (type == JIT_BOOL || (op == OP_not && type != JIT_I32))
                    return false;
                if (op == OP_plus)
                    break;
                if (op == OP_neg && type == JIT_F64) {
                    stack[d - 1] = jit_value(g, op, a, 0, 0, type, -1);
                    break;
                }
                rhs = jit_const(g, (op == OP_neg || op == OP_not) ? -1 : 1);
                if (op != OP_not && type == JIT_I32)
                    exit_id = jit_snapshot(g, s, pc, JIT_OVERFLOW);
                id = jit_value(g, op == OP_neg ? OP_mul : op == OP_not ? OP_xor :
                               (op == OP_dec || op == OP_post_dec) ? OP_sub : OP_add,
                               a, rhs, 0, type, exit_id);
                stack[next - 1] = id; // post_inc also preserves the old top
                break;
            case OP_add: case OP_sub: case OP_mul: case OP_div:
            case OP_and: case OP_or: case OP_xor:
            case OP_shl: case OP_sar: case OP_shr:
            case OP_lt: case OP_lte: case OP_gt: case OP_gte:
            case OP_eq: case OP_neq: case OP_strict_eq: case OP_strict_neq:
                a = stack[d - 2];
                rhs = stack[d - 1];
                if (!g->child && (op == OP_strict_eq || op == OP_strict_neq) &&
                    g->values[a].type == JIT_REF && g->values[rhs].type == JIT_REF &&
                    g->values[a].imm < JIT_METHOD_BASE && g->values[rhs].imm < JIT_METHOD_BASE &&
                    g->receivers.classes[g->values[a].imm] ==
                        g->receivers.classes[g->values[rhs].imm] &&
                    (g->receivers.classes[g->values[a].imm] == JS_CLASS_OBJECT ||
                     g->receivers.classes[g->values[a].imm] == JS_CLASS_STRING)) {
                    if (g->receivers.classes[g->values[a].imm] == JS_CLASS_STRING)
                        exit_id = jit_snapshot(g, s, pc, JIT_STRING_MISS);
                    stack[d - 2] = jit_value(g, JIT_IDENTITY, a, rhs, op, JIT_BOOL, exit_id);
                    break;
                }
                if (!jit_numeric(g->values[a].type) || !jit_numeric(g->values[rhs].type))
                    return jit_stop(g, block, pc);
                type = g->values[a].type == JIT_F64 || g->values[rhs].type == JIT_F64 ||
                       op == OP_div ? JIT_F64 : JIT_I32;
                if (op >= OP_lt && op <= OP_strict_neq)
                    type = JIT_BOOL;
                else if ((op == OP_or || op == OP_and || op == OP_xor ||
                          op == OP_shl || op == OP_sar || op == OP_shr) && type == JIT_F64) {
                    type = JIT_I32;
                    exit_id = jit_snapshot(g, s, pc, JIT_OVERFLOW);
                    if (g->values[a].type == JIT_F64)
                        a = jit_value(g, JIT_TRUNCATE, a, 0, 0, type, exit_id);
                    if (g->values[rhs].type == JIT_F64)
                        rhs = jit_value(g, JIT_TRUNCATE, rhs, 0, 0, type, exit_id);
                    if (op == OP_or && g->values[rhs].op == JIT_CONST && !g->values[rhs].imm) {
                        stack[d - 2] = a;
                        break;
                    }
                    if (op != OP_shr)
                        exit_id = -1;
                } else if (type == JIT_F64 && op != OP_add && op != OP_sub &&
                         op != OP_mul && op != OP_div)
                    return false;
                else if (type == JIT_I32 &&
                         (op == OP_add || op == OP_sub || op == OP_mul || op == OP_shr))
                    exit_id = jit_snapshot(g, s, pc, JIT_OVERFLOW);
                stack[d - 2] = jit_value(g, op, a, rhs, 0, type, exit_id);
                break;
            default:
                return jit_stop(g, block, pc);
            }
        }
        s->depth = next;
    }
    block->limit = g->value_count + 1;
    jit_use_state(g, s);
    if (!jit_edge(g, block, dest))
        return false;
    if (block->condition && !jit_edge(g, block, block->end))
        return false;
    return !g->full;
}

static bool jit_build_ssa(JITGraph *g, const JSFunctionBytecode *b)
{
    int i;
    /* Even a side exit preceding the first assignment must restore a
       numeric value. Reference-valued parameters always stay borrowed. */
    for (i = 0; i < g->slot_count; i++) {
        if (!g->walk_mask && (g->mutable_args & (UINT64_C(1) << i)) && !jit_numeric(g->input[i]))
            return false;
    }
    /* Widen each header phi and field at most once, reusing the CFG scan. */
    do {
        g->widen = false;
        jit_clear_calls(g);
        /* Widening can turn a previously compiled use (e.g. a string
           index) into a side exit. Rebuild guards from reachable uses only.
           Never keep a field indexed by a path from an earlier pass. */
        g->carried_int = g->entry_reads = 0;
        g->field_count = g->cursor_kind = 0;
#ifdef CONFIG_JIT_TDZ_CURSOR
        g->tdz_cursor = false;
#endif
        g->has_store = false;
        g->callback_count = 0;
        g->receivers.length_mask = g->receivers.write_mask = 0;
        g->receivers.probe_mask = UINT64_MAX;
        memset(g->targets, 0, sizeof(g->targets));
        g->recipe_count = g->slice_count = g->virtual_argument_sites = 0;
        g->value_count = g->exit_count = 0;
        for (i = 0; i < g->block_count; i++) {
            g->blocks[i].successors = 0;
            g->blocks[i].condition = 0;
            if (i && g->partial) {
                bool reachable = false;
                for (int j = 0; j < i && !reachable; j++) {
                    JITBlock *pred = &g->blocks[j];
                    for (int k = 0; k < pred->successors; k++)
                        reachable |= pred->target[k] == i;
                }
                if (!reachable)
                    continue;
            }
            if (!jit_build_block(g, i, b))
                return false;
        }
        if (g->carried_int & g->entry_reads)
            return false;
        if (g->walk_mask && (g->writes_elements || g->has_store || !g->path_count ||
                             g->element_count || g->method_count || g->inline_char_code ||
                             g->inline_slice))
            return false;
        uint64_t probes = 0;
        for (i = 0; i < g->field_count; i++) {
            JITField *field = &g->fields[i];
            if (field->has_key && field->receiver < JIT_MAX_SLOTS)
                probes |= UINT64_C(1) << field->receiver;
        }
        g->receivers.probe_mask &= probes;
        jit_finalize_fields(g);
        if (g->full)
            return false;
    } while (g->widen);
#ifdef CONFIG_JIT_TDZ_CURSOR
    /* The previous VM root is held until recovery. No call, allocation,
       or heap mutation may observe the delay or invalidate a borrowed
       element. Require an actual initialized backedge on every pass. */
    if (g->tdz_cursor) {
        int slot = g->cursor - 1;
        bool carried = false;
        if (g->cursor_kind != JIT_ELEMENT || g->has_store || g->recipe_count ||
            g->callback_count || g->direct_count || g->inline_count ||
            (g->entry_reads & (UINT64_C(1) << slot)))
            return false;
        for (i = 0; i < g->block_count; i++) {
            JITBlock *block = &g->blocks[i];
            for (int j = 0; j < block->successors; j++) {
                if (block->target[j] == 0) {
                    if (g->values[block->out.ids[slot]].op != JIT_ELEMENT)
                        return false;
                    carried = true;
                }
            }
        }
        if (!carried)
            return false;
    }
#endif
    /* A real callback can invalidate every borrowed heap address. Do not
       carry layout witnesses, element pointers or speculative callees
       through it. Check the entire graph, including later blocks. */
    if (g->callback_count && (g->folded_truth || g->field_count || g->path_count || g->method_count ||
        g->inline_count || g->direct_count || g->dependency_count || g->recipe_count ||
        g->has_array || g->has_typed || g->receivers.length_mask || g->element_count ||
        g->carried_int || g->walk_mask || g->cursor || g->mutable_args))
        return false;
    /* A partial OSR region must reach its own backedge. If only an
       inner cycle survives, leave that work to its independent site. */
    if (g->partial) {
        for (i = 0; i < g->block_count; i++) {
            JITBlock *block = &g->blocks[i];
            for (int j = 0; j < block->successors; j++) {
                int target = block->target[j];
                if (target < 0) {
                    int kind = g->exits[~target].info.kind;
                    if (kind == JIT_RETURN || kind == JIT_INVOKE)
                        return true;
                } else if (target == 0 || (g->function && target <= i)) {
                    return true;
                }
            }
        }
        return false;
    }
    return true;
}

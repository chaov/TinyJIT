/* Inline a pure acyclic callee or a frequently returning prefix. Guards
   restart at the caller's call PC, with the original interrupt budget. */
#include "math.inc"
#include "references.inc"

static no_inline JSValue jit_binding(JSObject *fn, int slot);
static bool jit_build_ssa(JITGraph *g, const JSFunctionBytecode *b);
static void jit_method_prologue(JITSite *site, const JSFunctionBytecode *b);

static void jit_clear_calls(JITGraph *g)
{
    int i;
    for (i = 0; i < g->direct_count; i++)
        js_free_rt(g->rt, g->calls[i].graph);
    g->direct_count = g->inline_count = 0;
    g->inline_blocks = g->block_inline_count = 0;
    g->method_count = g->element_count = g->path_count = 0;
    g->dependency_count = 0;
    g->inline_char_code = g->inline_slice = false;
}

/* Repeat lookup on each native entry. A descriptor can be replaced
   without changing the shape, and an own property can hide a prototype. */
static JSObject *jit_lookup_method(JSObject *p, JSAtom atom)
{
    for (int depth = 0; p && depth < 8; depth++, p = p->shape->proto) {
        JSProperty *pr;
        JSShapeProperty *prop;
        if ((p->class_id != JS_CLASS_OBJECT && p->class_id != JS_CLASS_C_FUNCTION) ||
            p->is_exotic)
            return NULL;
        prop = find_own_property(&pr, p, atom);
        if (!prop)
            continue;
        if ((prop->flags & JS_PROP_TMASK) || !JS_IsObject(pr->u.value))
            return NULL;
        return JS_VALUE_GET_OBJ(pr->u.value);
    }
    return NULL;
}

static uint64_t jit_target_id(JSRuntime *rt, JSFunctionBytecode *b)
{
    if (!b->jit_id && rt->jit_next_id != UINT64_MAX)
        b->jit_id = ++rt->jit_next_id;
    return b->jit_id;
}

static JSValue js_object_hasOwnProperty(JSContext *, JSValueConst, int, JSValueConst *);
static JSValue js_object_hasOwn(JSContext *, JSValueConst, int, JSValueConst *);
static JSValue js_function_call(JSContext *, JSValueConst, int, JSValueConst *);

enum { JIT_HAS_METHOD = JIT_BUILTIN_SLICE + 1, JIT_HAS_STATIC, JIT_HAS_CALL };

/* Validate both callable slots in fn.call(obj, key). The inner poll
   belongs to the realm of Function.prototype.call. */
static int jit_method_kind(JSContext *ctx, JSObject *receiver, JSObject *fn)
{
    if (fn->class_id == JS_CLASS_C_FUNCTION && fn->u.cfunc.cproto == JS_CFUNC_generic) {
        JSCFunction *entry = fn->u.cfunc.c_function.generic;
        if (entry == js_object_hasOwnProperty)
            return JIT_HAS_METHOD;
        if (entry == js_object_hasOwn)
            return JIT_HAS_STATIC;
        if (entry == js_function_call && fn->u.cfunc.realm == ctx &&
            receiver->class_id == JS_CLASS_C_FUNCTION &&
            receiver->u.cfunc.cproto == JS_CFUNC_generic &&
            receiver->u.cfunc.c_function.generic == js_object_hasOwnProperty)
            return JIT_HAS_CALL;
    }
    return jit_math_kind(fn);
}

/* Shape and prototype membership cannot change in native code. Stores
   replace existing values only. Hoist the pure lookup alongside field
   loads, but charge the calls only when execution reaches their PC. */
static int jit_has(JITGraph *g, JITState *state, int pc, int object, int key, int polls)
{
    JITValue *o = &g->values[object], *k = &g->values[key];
    if (g->child || g->cursor || g->walk_mask || g->field_count == JIT_MAX_FIELDS ||
        o->type != JIT_REF || o->imm >= JIT_METHOD_BASE ||
        (g->receivers.classes[o->imm] != JS_CLASS_OBJECT &&
         g->receivers.classes[o->imm] != JS_CLASS_PROXY) ||
        k->type != JIT_REF || k->imm >= JIT_METHOD_BASE ||
        g->receivers.classes[k->imm] != JS_CLASS_STRING)
        return 0;
    int field = g->field_count++;
    g->fields[field] = (JITField){ .receiver = o->imm, .has_key = k->imm + 1, .polls = polls };
    int exit_id = polls ? jit_snapshot(g, state, pc, JIT_POLL) : -1;
    return jit_value(g, JIT_HAS, 0, 0, field, JIT_BOOL, exit_id);
}

static int jit_method_ref(JITGraph *g, int receiver, JSAtom atom)
{
    JSObject *fn;
    JITMethod *method;
    int slot;
    bool string = g->receivers.classes[receiver] == JS_CLASS_STRING;
    if ((g->child && !string) || g->method_count == JIT_MAX_CALLS || receiver >= JIT_METHOD_BASE)
        return 0;
    if (string && atom != JS_ATOM_charCodeAt && atom != JS_ATOM_slice)
        return 0;
    fn = string ? jit_string_target(g->realm, atom) : jit_lookup_method(g->objects[receiver], atom);
    if (!fn)
        return 0;
    method = &g->methods[g->method_count];
    *method = (JITMethod){ .atom = atom, .receiver = receiver,
                           .intrinsic = string ? JIT_BUILTIN_CHAR_CODE :
                                        jit_method_kind(g->realm, g->objects[receiver], fn) };
    if (string && atom == JS_ATOM_slice)
        method->intrinsic = JIT_BUILTIN_SLICE;
    if (!method->intrinsic) {
        if (fn->class_id != JS_CLASS_BYTECODE_FUNCTION)
            return 0;
        method->target = jit_target_id(g->rt, fn->u.func.function_bytecode);
        if (!method->target)
            return 0;
    }
    slot = JIT_METHOD_BASE + g->method_count++;
    g->objects[slot] = fn;
    g->receivers.classes[slot] = fn->class_id;
    return jit_value(g, JIT_METHOD, 0, 0, slot, JIT_REF, -1);
}

/* Require a short, frequently returning prefix. A single unsupported
   instruction within that prefix still rejects the inline candidate. */
static int jit_hot_end(const JSFunctionBytecode *b)
{
    const JITSite *site = b->jit_function;
    if (site && site->returned >= 16 &&
        site->returned >= 3 * site->abandoned &&
        site->return_end > 0 && site->return_end <= 192 &&
        (b->closure_var_count || b->byte_code_len > 96))
        return site->return_end;
    return b->byte_code_len;
}

static bool jit_build_leaf(JITGraph *leaf, const JSFunctionBytecode *b,
                           JITGraph *caller, const int *args, int receiver, int end)
{
    JITSite site = {0};
    int i;
    bool returned = false;
    int captures = 0;
    leaf->function = leaf->child = true;
    leaf->rt = caller->rt;
    leaf->realm = b->realm;
    leaf->parent = caller;
    leaf->inline_depth = caller->inline_depth + 1;
    if (receiver >= 0)
        jit_method_prologue(&site, b);
    leaf->header = site.header;
    leaf->end = end;
    leaf->partial = end != b->byte_code_len;
    if (!jit_scan(leaf, b))
        return false;
    for (i = 0; i < leaf->block_count; i++)
        if (leaf->blocks[i].loop_header)
            return false;
    int slots = leaf->slot_count;
    for (i = 0; i < slots; i++) {
        int slot = leaf->slot[i];
        if (slot >= JIT_CLOSURE) {
            JSValue val = jit_binding(leaf->closure, slot);
            /* A detached numeric binding cannot alias a live caller slot.
               Reload it from the actual closure at each region entry. */
            if (slot < JIT_GLOBAL && JS_IsNumber(val) && !caller->child &&
                leaf->block_count == 1 &&
                leaf->closure->u.func.var_refs[slot - JIT_CLOSURE]->is_detached) {
                captures++;
                leaf->input[i] = JIT_F64;
                continue;
            }
            if (!JS_IsObject(val) || JS_VALUE_GET_OBJ(val)->class_id != JS_CLASS_BYTECODE_FUNCTION)
                return false;
            leaf->input[i] = JIT_REF;
            leaf->objects[i] = JS_VALUE_GET_OBJ(val);
            leaf->receivers.classes[i] = JS_CLASS_BYTECODE_FUNCTION;
            continue;
        }
        if (slot < JIT_ARG && slot + 1 != site.this_slot) {
            leaf->input[i] = JIT_UNDEF;
            continue;
        }
        int source = slot < JIT_ARG ? receiver : args[slot - JIT_ARG];
        JITValue *arg = &caller->values[source];
        leaf->input[i] = arg->type;
        if (arg->type == JIT_REF) {
            leaf->ref_slots[i] = arg->imm;
            leaf->receivers.classes[i] = caller->receivers.classes[arg->imm];
        } else if (arg->type == JIT_VIRTUAL) {
            /* Give each captured scalar an entry phi. Negative slot keys
               name SSA ids in the caller, never interpreter frame slots.
               The original pre-call snapshot owns materialization. */
            leaf->virtual_parameter = true;
            int n = leaf->ref_slots[i] = arg->imm;
            JITInitializer *init = &leaf->initializers[n];
            *init = caller->initializers[n];
            for (int j = 0; j < init->count; j++) {
                int id = init->inputs[j];
                JITType type = caller->values[id].type;
                int input = jit_slot(leaf, -id);
                if (input < 0 || (!jit_numeric(type) && type != JIT_BOOL))
                    return false;
                leaf->input[input] = type;
                init->inputs[j] = input + 1;
            }
        }
    }
    if (!jit_build_ssa(leaf, b))
        return false;
    if (captures && (leaf->inline_count || leaf->partial ||
                     caller->dependency_count + captures > JIT_MAX_CALLS))
        return false;
    for (i = 0; i < leaf->slot_count; i++)
        if (leaf->slot[i] >= JIT_CLOSURE && leaf->input[i] != JIT_F64 && !leaf->targets[i])
            return false;
    for (i = 0; i < leaf->exit_count; i++) {
        JITSnapshot *snap = &leaf->exits[i];
        if (snap->info.kind == JIT_RETURN) {
            JITType type;
            if (snap->info.depth != 1)
                return false;
            type = leaf->values[snap->state.ids[leaf->slot_count]].type;
            if ((!jit_numeric(type) && type != JIT_BOOL) ||
                (returned && (type == JIT_BOOL) != (leaf->result_type == JIT_BOOL)))
                return false;
            if (!returned || type == JIT_F64)
                leaf->result_type = type;
            returned = true;
        } else if (snap->info.kind != JIT_OVERFLOW && snap->info.kind != JIT_POLL &&
                   snap->info.kind != JIT_STRING_MISS &&
                   !(leaf->inline_count && snap->info.kind == JIT_CALL_MISS) &&
                   !(leaf->partial && snap->info.kind == JIT_LEAVE)) {
            return false;
        }
    }
    return returned;
}

/* Clone the callee into the caller's SSA numbering. Reserve a disjoint
   slice at the end of blocks[] so outer bytecode offsets and edges stay
   valid. Return edges converge on one typed result phi. */
static int jit_inline_call(JITGraph *g, const JITGraph *leaf, const JITState *state,
                           int pc, int numeric, const int *args, int poll, int flags)
{
    int ids[JIT_MAX_SLOTS + JIT_PATH_VALUES + 1] = {0};
    int i, result, bailout = -1, cold = -1, base = 0, join = 0;
    bool multi = leaf->block_count > 1;
    bool eager = multi || leaf->method_count || leaf->inline_count;
    /* The cloned IR uses only the length and indices. The method lookup
       must still be guarded at every outer entry, including nested calls. */
    g->inline_slice |= leaf->inline_slice || leaf->slice_count != 0;
    if (eager) {
        g->exits[poll].restore_budget = true;
        flags |= JIT_EAGER_POLL;
    }
    if (multi) {
        g->inline_blocks += leaf->block_count + 1;
        base = JIT_MAX_BLOCKS - g->inline_blocks;
        if (base < g->block_count)
            return 0;
        join = base + leaf->block_count;
        g->block_inline_count++;
    }
    int begin = jit_value(g, JIT_INLINE_BEGIN, 0, 0, base, JIT_UNDEF, poll);
    if (!begin)
        return 0;
    for (i = 1; i <= leaf->slot_count; i++) {
        int slot = leaf->slot[i - 1];
        if (slot < 0)
            ids[i] = -slot;
        else if (slot >= JIT_ARG && slot < JIT_CLOSURE)
            ids[i] = args[slot - JIT_ARG];
        else if (slot >= JIT_CLOSURE && leaf->input[i - 1] == JIT_F64) {
            /* Load after the call poll. Its snapshot still needs every
               argument, including ones not used by this callee. */
            int dep = g->dependency_count++;
            g->dependencies[dep] = (JITDependency){ 0, leaf->closure_owner, slot };
            ids[i] = jit_value(g, JIT_CAPTURE, 0, 0, dep, JIT_F64, -1);
        }
    }
    int delta = g->value_count - leaf->slot_count;
    for (; i <= leaf->value_count; i++) {
        const JITValue *v = &leaf->values[i];
        int exit_id = -1;
        int op = v->op;
        int imm = v->imm;
        /* Nested calls run unconditionally in the first block. Flatten
           their polls onto the outer pre-call snapshot. Leave a no-op
           for each deferred commit to preserve SSA and block numbering. */
        if (op == JIT_INLINE_BEGIN || op == JIT_HELPER_POLL) {
            op = JIT_HELPER_POLL;
            exit_id = poll;
        } else if (op == JIT_INLINE_END) {
            op = JIT_CONST;
            imm = 0;
        }
        /* Map arguments one level at a time. Paths already use the
           final frame's numbering, even inside a nested helper. */
        if (imm < JIT_PATH_BASE && (op == JIT_STRING_BOUNDS ||
            op == JIT_CHAR_CODE || op == JIT_STRING_LENGTH))
            imm = leaf->ref_slots[imm];
        if (v->op == JIT_CHAR_CODE) {
            g->inline_char_code = true;
            exit_id = poll;
        } else if (v->exit_id >= 0 && exit_id < 0) {
            if (bailout < 0) {
                bailout = jit_snapshot(g, state, pc, JIT_CALL_MISS);
                g->exits[bailout].restore_budget = eager;
            }
            exit_id = bailout;
        }
        if ((v->lhs && !ids[v->lhs]) || (v->rhs && !ids[v->rhs]))
            return 0;
        ids[i] = jit_value(g, op, ids[v->lhs], ids[v->rhs], imm, v->type, exit_id);
        if (g->full)
            return 0;
        g->values[ids[i]].number = v->number;
    }
    if (multi) {
        for (i = leaf->slot_count + 1; i <= leaf->value_count; i++) {
            JITValue *v = &g->values[ids[i]];
            v->last_use = max_int(v->last_use, leaf->values[i].last_use + delta);
        }
        for (i = 0; i < leaf->block_count; i++) {
            const JITBlock *src = &leaf->blocks[i];
            JITBlock *dst = &g->blocks[base + i];
            *dst = *src;
            dst->first = i ? src->first + delta : begin + 1;
            dst->limit = src->limit + delta;
            dst->poll = src->poll < 0 ? -1 : poll;
            dst->condition = ids[src->condition];
            for (int j = 0; j < src->successors; j++) {
                int to = src->target[j];
                if (to >= 0) {
                    dst->target[j] = base + to;
                } else if (leaf->exits[~to].info.kind == JIT_RETURN) {
                    dst->target[j] = join;
                } else {
                    if (cold < 0) {
                        cold = jit_snapshot(g, state, pc, JIT_HOT_EXIT);
                        g->exits[cold].restore_budget = true;
                    }
                    dst->target[j] = ~cold;
                }
            }
            for (int j = 0; j < leaf->slot_count + src->out.depth; j++)
                dst->out.ids[j] = ids[src->out.ids[j]];
        }
        result = jit_value(g, JIT_PHI, 0, 0, leaf->slot_count, leaf->result_type, -1);
        g->blocks[join] = (JITBlock){ .first = result, .limit = result + 1, .poll = -1 };
    } else {
        result = ids[leaf->blocks[0].out.ids[leaf->slot_count]];
    }
    if (eager || bailout >= 0)
        jit_use_state(g, state);
    /* A later miss replays the entire pure call. Count its inner calls
       only on success, without charging their interrupt polls twice. */
    if (leaf->inline_count) {
        for (i = leaf->slot_count + 1; i <= leaf->value_count; i++) {
            const JITValue *v = &leaf->values[i];
            if (v->op == JIT_INLINE_END)
                jit_value(g, JIT_INLINE_END, 0, 0, v->imm | (JIT_EAGER_POLL << 8), JIT_UNDEF, -1);
        }
    }
    jit_value(g, JIT_INLINE_END, 0, 0, numeric | (flags << 8), JIT_UNDEF, -1);
    g->inline_count += 1 + leaf->inline_count;
    return g->full ? 0 : result;
}

/* Ordinary calls inside OSR may execute arbitrary code. The caller has
   no captured frame slots. Only the callee itself may be an external
   binding, and its identity must survive the call to keep running. */
static int jit_build_callback(JITGraph *g, JITState *s, int pc, int argc, bool discard)
{
    if (g->function || g->child || g->callback_count == JIT_MAX_CALLS)
        return 0;
    int pos = g->slot_count + s->depth - argc - 1;
    JITValue *fn = &g->values[s->ids[pos]];
    if (fn->type != JIT_REF || (unsigned)fn->imm >= g->slot_count)
        return 0;
    JSClassID cls = g->receivers.classes[fn->imm];
    if (cls != JS_CLASS_BYTECODE_FUNCTION && cls != JS_CLASS_C_FUNCTION)
        return 0;
    for (int i = 0; i < g->slot_count; i++) {
        if (g->slot[i] >= JIT_CLOSURE && i != fn->imm)
            return 0;
    }
    int exit = jit_snapshot(g, s, pc, JIT_COMMITTED);
    g->exits[exit].info.extra = argc;
    g->exits[exit].info.discard = discard;
    g->callback_count++;
    return jit_value(g, JIT_CALLBACK, 0, 0, argc, discard ? JIT_UNDEF : JIT_F64, exit);
}

static int jit_build_call(JITGraph *g, const JSFunctionBytecode *caller,
                          JITState *state, int pc, int argc, bool method)
{
    const int *args = state->ids + g->slot_count + state->depth - argc;
    const JITValue *target = &g->values[args[-1]];
    JSFunctionBytecode *b;
    JITGraph *leaf;
    int i, poll, slot, result = 0, numeric = 0, flags = 0, receiver = -1;
    bool bool_arg = false, virtual_arg = false;
    if (g->direct_count + g->inline_count >= JIT_MAX_CALLS || target->type != JIT_REF)
        return 0;
    slot = target->imm;
    if (method) {
        if (target->op != JIT_METHOD)
            return 0;
        JITMethod *m = &g->methods[slot - JIT_METHOD_BASE];
        receiver = args[-2];
        if (g->values[receiver].type != JIT_REF || g->values[receiver].imm != m->receiver)
            return 0;
        if (m->intrinsic == JIT_HAS_METHOD)
            return argc == 1 ? jit_has(g, state, pc, receiver, args[0], 1) : 0;
        if (m->intrinsic == JIT_HAS_STATIC || m->intrinsic == JIT_HAS_CALL)
            return argc == 2 ? jit_has(g, state, pc, args[0], args[1],
                                        m->intrinsic == JIT_HAS_CALL ? 2 : 1) : 0;
        if (m->intrinsic == JIT_BUILTIN_SLICE)
            return jit_slice(g, state, pc, m->receiver, args, argc);
        if (m->intrinsic == JIT_BUILTIN_CHAR_CODE) {
            if (argc != 1 || g->values[args[0]].type != JIT_I32)
                return 0;
            int miss = jit_snapshot(g, state, pc, JIT_STRING_MISS);
            jit_value(g, JIT_STRING_BOUNDS, args[0], 0, m->receiver, JIT_UNDEF, miss);
            poll = jit_snapshot(g, state, pc, JIT_POLL);
            return jit_value(g, JIT_CHAR_CODE, args[0], 0, m->receiver, JIT_I32, poll);
        }
        if (m->intrinsic)
            return jit_math_call(g, m->intrinsic, args, argc, jit_snapshot(g, state, pc, JIT_POLL));
        flags |= JIT_METHOD_CALL;
    } else if (slot >= JIT_MAX_SLOTS) {
        return 0;
    }
    if (g->receivers.classes[slot] != JS_CLASS_BYTECODE_FUNCTION)
        return 0;
    /* Only the outer callee may branch. Every nested call must read
       a guarded binding and dominate every successful outer return. */
    if (g->inline_depth >= JIT_INLINE_DEPTH ||
        (g->child && (method || g->slot[slot] < JIT_CLOSURE || pc >= g->blocks[0].end)))
        return 0;
    b = g->objects[slot]->u.func.function_bytecode;
    int end = g->child ? b->byte_code_len : jit_hot_end(b);
    if (b == caller || b->realm != caller->realm || b->func_kind != JS_FUNC_NORMAL ||
        b->arg_count != argc || b->var_ref_count ||
        b->var_count > JIT_MAX_SLOTS || b->stack_size > JIT_MAX_STACK ||
        end > 192)
        return 0;
    for (i = 0; i < argc; i++) {
        JITValue *arg = &g->values[args[i]];
        if (jit_numeric(arg->type))
            numeric++;
        else if (arg->type == JIT_BOOL)
            bool_arg = true;
        else if (arg->type == JIT_VIRTUAL && !g->child && !virtual_arg) {
            virtual_arg = true;
            flags |= g->recipes[arg->imm].source ? JIT_STRING_CALL : JIT_OBJECT_CALL;
            /* Only the last reference dying at this call proves that the
               entire allocation was eliminated on the successful path. */
            flags |= JIT_ELIDED_CALL;
            for (const int *p = state->ids; p < args; p++)
                if (*p == args[i])
                    flags &= ~JIT_ELIDED_CALL;
        } else if (arg->type == JIT_REF && g->receivers.classes[arg->imm] == JS_CLASS_STRING)
            flags |= JIT_STRING_CALL;
        else if (arg->type == JIT_REF && g->receivers.classes[arg->imm] == JS_CLASS_OBJECT)
            flags |= JIT_OBJECT_CALL;
        else
            return 0;
    }
    JITGraph *owner = jit_owner_graph(g);
    int fields = owner->field_count, paths = owner->path_count;
    int deps = owner->dependency_count;
    if (g->child && deps == JIT_MAX_CALLS)
        return 0;
    uint64_t target_id = jit_target_id(g->rt, b);
    if (!target_id)
        return 0;
    leaf = js_malloc_rt(g->rt, sizeof(*leaf));
    if (!leaf) {
        owner->allocation_failed = true;
        return 0;
    }
    jit_reset_graph(leaf);
    leaf->closure = g->objects[slot];
    leaf->closure_owner = slot;
    if (g->child) {
        owner->dependencies[owner->dependency_count++] = (JITDependency){
            target_id, g->closure_owner, g->slot[slot]
        };
        leaf->closure_owner = ~deps;
    }
    if (!jit_build_leaf(leaf, b, g, args, receiver, end))
        goto reject;
    for (i = leaf->slot_count + 1; i <= leaf->value_count; i++) {
        const JITValue *v = &leaf->values[i];
        if (v->op == JIT_STRING_LENGTH || v->op == JIT_CHAR_CODE)
            flags |= JIT_STRING_CALL;
        if (v->op == JIT_PATH || (v->op == JIT_FIELD &&
            owner->fields[v->imm].receiver >= JIT_PATH_BASE &&
            owner->fields[v->imm].receiver < JIT_METHOD_BASE))
            flags |= JIT_NESTED_CALL;
    }
    int count = leaf->value_count - leaf->slot_count;
    bool multi = leaf->block_count > 1;
    bool needs_frame = (flags & (JIT_STRING_CALL | JIT_NESTED_CALL)) || leaf->partial ||
                       bool_arg || virtual_arg || g->child || leaf->inline_count;
    int blocks = needs_frame ? JIT_PATH_BLOCKS : JIT_INLINE_BLOCKS;
    int limit = needs_frame ? JIT_PATH_VALUES : multi ? JIT_BLOCK_VALUES : JIT_INLINE_LIMIT;
    bool expand = count <= limit && (!multi || (leaf->block_count <= blocks &&
                  g->block_count + g->inline_blocks + leaf->block_count < JIT_MAX_BLOCKS));
    /* Direct children have a private frame without the parent's captures. */
    if (leaf->recipe_count && (!expand || leaf->partial))
        goto reject;
    if (!expand) {
        for (i = 0; i < leaf->slot_count; i++)
            if (leaf->slot[i] >= JIT_CLOSURE && leaf->input[i] == JIT_F64)
                goto reject;
    }
    if ((g->child && multi) || (!expand && needs_frame) ||
        g->direct_count + g->inline_count + leaf->inline_count >= JIT_MAX_CALLS)
        goto reject;
    if (!method)
        g->targets[slot] = target_id;
    poll = jit_snapshot(g, state, pc, JIT_POLL);
    if (expand && multi)
        flags |= JIT_BLOCK_CALL;
    if (!g->direct_count && !g->inline_count) {
        g->common_arity = numeric;
        g->common_flags = flags;
    } else {
        if (g->common_arity != numeric)
            g->common_arity = -1;
        if (g->common_flags != flags)
            g->common_flags = -1;
    }
    if (leaf->inline_count)
        g->common_flags = g->common_arity = -1;
    if (expand) {
        result = jit_inline_call(g, leaf, state, pc, numeric, args, poll, flags);
        if (result && virtual_arg)
            g->virtual_argument_sites++;
        js_free_rt(g->rt, leaf);
    } else {
        int index = g->direct_count++;
        JITCall *call = &g->calls[index];
        call->graph = leaf;
        call->argc = argc;
        call->numeric = numeric;
        call->flags = flags;
        memcpy(call->args, args, argc * sizeof(*args));
        call->fail_exit = jit_snapshot(g, state, pc, JIT_CALL_MISS);
        result = jit_value(g, JIT_DIRECT, 0, 0, index, leaf->result_type, poll);
    }
    return result;
reject:
    /* A rejected candidate must not add a guard to the surviving caller. */
    owner->field_count = fields;
    owner->path_count = paths;
    owner->dependency_count = deps;
    js_free_rt(g->rt, leaf);
    return 0;
}

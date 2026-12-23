/* Feedback belongs to bytecode, never to a process-wide native code cache.
   A materialized literal can retain its shape, never the instance. */
typedef sljit_sw (SLJIT_FUNC *JITEntry)(JITFrame *);

static uint64_t jit_now(void)
{
#ifndef QJS_DISABLE_OS_CLOCK
    struct timespec t;
    if (!clock_gettime(CLOCK_MONOTONIC, &t))
        return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
#endif
    return 0;
}

static void jit_observe(JSRuntime *rt, JITSite *site, const JSFunctionBytecode *b,
                        const JSStackFrame *sf)
{
    int i, which;
    for (which = 0; which < 2; which++) {
        JSValue *buf = which ? sf->arg_buf : sf->var_buf;
        int n = which ? b->arg_count : b->var_count;
        for (i = 0; i < min_int(n, 16); i++) {
            uint32_t mask = 1u << (which * 16 + i);
            int tag = JS_VALUE_GET_TAG(buf[i]);
            rt->jit_stats.feedback_samples++;
            if (tag == JS_TAG_INT) {
                site->ints |= mask;
                rt->jit_stats.int_samples++;
            } else if (JS_TAG_IS_FLOAT64(tag)) {
                site->floats |= mask;
            } else {
                site->other |= mask;
            }
        }
    }
}

static no_inline JSValue jit_binding(JSObject *fn, int slot)
{
    if (slot < JIT_GLOBAL)
        return *fn->u.func.var_refs[slot - JIT_CLOSURE]->pvalue;
    /* Match the ordinary data-property paths of JS_GetGlobalVar.
       Never run a getter, a proxy trap or lazy initialization here. */
    JSFunctionBytecode *b = fn->u.func.function_bytecode;
    JSContext *ctx = b->realm;
    JSAtom atom = get_u32(b->byte_code_buf + (slot - JIT_GLOBAL) + 1);
    JSProperty *pr;
    JSShapeProperty *prop = find_own_property(&pr, JS_VALUE_GET_OBJ(ctx->global_var_obj), atom);
    if (!prop && JS_IsObject(ctx->global_obj))
        prop = find_own_property(&pr, JS_VALUE_GET_OBJ(ctx->global_obj), atom);
    return prop && !(prop->flags & JS_PROP_TMASK) ? pr->u.value : JS_UNDEFINED;
}

/* Keep ordinary argument and local loads inline on every VM entry. */
static inline JSValue jit_frame_input(JSStackFrame *sf, int slot)
{
    assert(slot < JIT_CLOSURE);
    return slot >= JIT_ARG ? sf->arg_buf[slot - JIT_ARG] : sf->var_buf[slot];
}

static inline JSValue jit_input(JSStackFrame *sf, int slot)
{
    if (unlikely(slot >= JIT_CLOSURE))
        return jit_binding(JS_VALUE_GET_OBJ(sf->cur_func), slot);
    return jit_frame_input(sf, slot);
}

static bool jit_supported_view(JSObject *p)
{
    JSClassID cls = p->class_id;
    if (!p->fast_array ||
        (!(cls >= JS_CLASS_UINT8C_ARRAY && cls <= JS_CLASS_UINT32_ARRAY) &&
         cls != JS_CLASS_FLOAT32_ARRAY && cls != JS_CLASS_FLOAT64_ARRAY))
        return false;
    JSTypedArray *ta = p->u.typed_array;
    return ta && ta->buffer && !ta->buffer->u.array_buffer->shared && !typed_array_is_oob(p);
}

static bool jit_input_type(JSValue val, JITType *type)
{
    if (JS_VALUE_GET_TAG(val) == JS_TAG_INT) {
        *type = JIT_I32;
    } else if (JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(val))) {
        *type = JIT_F64;
    } else if (JS_IsBool(val)) {
        *type = JIT_BOOL;
    } else if (JS_VALUE_GET_TAG(val) == JS_TAG_STRING) {
        *type = JIT_REF;
    } else if (JS_VALUE_GET_TAG(val) == JS_TAG_OBJECT) {
        JSObject *p = JS_VALUE_GET_OBJ(val);
        if (p->class_id != JS_CLASS_BYTECODE_FUNCTION &&
            !(p->class_id == JS_CLASS_OBJECT && !p->is_exotic) &&
            !(p->class_id == JS_CLASS_ARRAY && p->fast_array) &&
            !jit_supported_view(p))
            return false;
        *type = JIT_REF;
    } else {
        return false;
    }
    return true;
}

static JSValue js_typed_array_get_length(JSContext *ctx, JSValueConst this_val);

/* Walk only ordinary prototypes. A getter can be replaced in place
   without changing the property layout, so check the entry point too. */
static bool jit_builtin_length(JSObject *view)
{
    JSObject *p;
    int depth = 0;
    if (find_own_property1(view, JS_ATOM_length))
        return false;
    for (p = view->shape->proto; p && depth++ < 8; p = p->shape->proto) {
        JSProperty *pr;
        JSShapeProperty *prop;
        JSObject *getter;
        if (p->class_id != JS_CLASS_OBJECT || p->is_exotic)
            return false;
        prop = find_own_property(&pr, p, JS_ATOM_length);
        if (!prop)
            continue;
        if ((prop->flags & JS_PROP_TMASK) != JS_PROP_GETSET)
            return false;
        getter = pr->u.getset.getter;
        return getter && getter->class_id == JS_CLASS_C_FUNCTION &&
               getter->u.cfunc.cproto == JS_CFUNC_getter &&
               getter->u.cfunc.c_function.getter == js_typed_array_get_length;
    }
    return false;
}

static bool jit_unpack_view(JITFrame *frame, const JITReceivers *r, int i, JSValue val)
{
    JSObject *p;
    if (!JS_IsObject(val))
        return false;
    p = JS_VALUE_GET_OBJ(val);
    /* Revalidate resizable buffers after every poll. The native region
       is call-free and cannot resize, detach or run concurrent JS. */
    if (p->class_id != r->classes[i] || !jit_supported_view(p) ||
        ((r->write_mask & (UINT64_C(1) << i)) && typed_array_is_immutable(p)) ||
        ((r->length_mask & (UINT64_C(1) << i)) && !jit_builtin_length(p)))
        return false;
    frame->slots[i].data = p->u.array.u.ptr; // already includes byteOffset
    frame->length[i] = frame->count[i] = p->u.array.count;
    return true;
}

static inline JSValue *jit_field_address(JSRuntime *rt, JITField *f, JSObject *obj)
{
    JSShape *sh = obj->shape;
    JSValue *ptr;
    int i;
    for (i = 0; i < f->layout_count; i++) {
        const JITLayout *layout = &f->layouts[i];
        JSShapeProperty *prop;
        if (sh->is_hashed != layout->hashed || (layout->hashed && sh->hash != layout->hash) ||
            sh->prop_count != layout->count)
            continue;
        /* Hash collisions and in-place descriptor changes are possible.
           Only use an offset whose name and validated flags still match. */
        prop = &get_shape_prop(sh)[layout->offset];
        if (prop->atom == f->atom && prop->flags == layout->flags)
            return &obj->prop[layout->offset].u.value;
    }
    ptr = jit_add_layout(f, obj);
    if (ptr)
        rt->jit_stats.shape_extensions++;
    return ptr;
}

static inline bool jit_unpack_ref(JSContext *ctx, JITFrame *frame, JSClassID cls, int i, JSValue v)
{
    if (unlikely(cls == JS_CLASS_STRING)) {
        if (JS_VALUE_GET_TAG(v) != JS_TAG_STRING)
            return false; // ropes require flattening in the VM
        JSString *p = JS_VALUE_GET_STRING(v);
        frame->refs[i] = p;
        frame->slots[i].data = strv(p);
        frame->length[i] = p->len;
        frame->count[i] = p->is_wide_char;
        return true;
    }
    if (!JS_IsObject(v) || JS_VALUE_GET_OBJ(v)->class_id != cls)
        return false;
    JSObject *obj = JS_VALUE_GET_OBJ(v);
    frame->refs[i] = obj;
    if (likely(cls == JS_CLASS_OBJECT || cls == JS_CLASS_C_FUNCTION))
        return !obj->is_exotic && !obj->is_HTMLDDA;
    assert(cls == JS_CLASS_ARRAY);
    if (!js_get_fast_array(ctx, v, &frame->slots[i].elements, &frame->count[i]))
        return false;
    JSValue length = obj->prop[0].u.value;
    if (JS_VALUE_GET_TAG(length) != JS_TAG_INT)
        return false;
    frame->length[i] = JS_VALUE_GET_INT(length);
    return true;
}

static bool jit_unpack_fields(JSRuntime *rt, JITFrame *frame, JITCode *code)
{
    int i;
    for (i = 0; i < code->field_count; i++) {
        JITField *f = &code->fields[i];
        JSValue *ptr;
        JSObject *obj;
        if (unlikely(f->receiver >= JIT_ELEMENT_BASE)) {
            int index = f->receiver - JIT_ELEMENT_BASE;
            if (!(obj = jit_array_sample(frame->refs[code->element_slots[index]])))
                return false;
            ptr = jit_field_address(rt, f, obj);
            if (!ptr)
                return false;
            frame->shapes[index] = obj->shape;
            frame->offsets[i] = (uint8_t *)ptr - (uint8_t *)obj->prop;
            continue;
        }
        obj = frame->refs[f->receiver];
        if (unlikely(f->has_key)) {
            JSString *key = frame->refs[f->has_key - 1];
            int result = js_fast_has_key(rt, obj, key, f->polls != 0);
            if (result < 0)
                return false;
            frame->fields[i].i32 = result;
            continue;
        }
        ptr = jit_field_address(rt, f, obj);
        if (!ptr)
            return false;
        if (unlikely(f->string_source)) {
            if (JS_VALUE_GET_TAG(*ptr) != JS_TAG_STRING)
                return false;
            frame->fields[i].data = ptr;
        } else if (unlikely(code->walk_mask || code->cursor == f->receiver + 1)) {
            frame->offsets[i] = (uint8_t *)ptr - (uint8_t *)obj->prop;
        } else if (f->reload) {
            if (!JS_IsNumber(*ptr) ||
                (f->read && !f->fp && JS_VALUE_GET_TAG(*ptr) != JS_TAG_INT))
                return false;
            frame->fields[i].data = ptr;
        } else if (f->fp) {
            if (!js_arith_to_float64(*ptr, &frame->fields[i].f64))
                return false;
        } else {
            if (JS_VALUE_GET_TAG(*ptr) != JS_TAG_INT)
                return false;
            frame->fields[i].i32 = JS_VALUE_GET_INT(*ptr);
        }
    }
    return true;
}

#ifdef ENABLE_DUMPS
static void jit_dump_ssa(JITGraph *g, JITSite *site)
{
    int i, j;
    fprintf(stderr, "JIT SSA %s [%d,%d) blocks=%d values=%d exits=%d\n",
            site->function ? (g->partial ? "partial" : "function") : "loop", site->header, g->end,
            g->block_count, g->value_count, g->exit_count);
    for (i = 0; i < g->block_count; i++) {
        JITBlock *block = &g->blocks[i];
        if (!block->successors)
            continue;
        fprintf(stderr, "  B%d pc=%d depth=%d\n", i, block->start, block->in.depth);
        for (j = block->first; j < block->limit; j++) {
            JITValue *v = &g->values[j];
            const char *type = v->type == JIT_UNDEF ? "undef" :
                               v->type == JIT_REF ? "ref" : v->type == JIT_BOOL ?
                               "bool" : v->type == JIT_F64 ? "f64" : "i32";
            fprintf(stderr, "    v%d:%s = ", j, type);
            if (v->op >= JIT_PATH && v->op <= JIT_CAPTURE) {
                static const char *const names[] = {
                    "path", "identity", "string_length", "string_bounds", "char_code",
                    "link", "cursor_field", "truncate", "helper_poll", "has", "capture"
                };
                fprintf(stderr, "%s %d exit=%d\n", names[v->op - JIT_PATH], v->imm, v->exit_id);
            } else if (v->op == JIT_METHOD || v->op == JIT_MATH || v->op == JIT_ELEMENT)
                fprintf(stderr, "%s %d exit=%d\n", v->op == JIT_METHOD ? "method" :
                        v->op == JIT_MATH ? "math" : "element", v->imm, v->exit_id);
            else if (v->op == JIT_CALLBACK)
                fprintf(stderr, "callback argc=%d exit=%d\n", v->imm, v->exit_id);
            else if (v->op == JIT_INLINE_BEGIN || v->op == JIT_INLINE_END || v->op == JIT_DIRECT)
                fprintf(stderr, "%s %d exit=%d\n", v->op == JIT_DIRECT ? "direct" :
                        v->op == JIT_INLINE_BEGIN ? "inline_begin" : "inline_end", v->imm, v->exit_id);
            else if (v->op == JIT_CONST && v->type == JIT_F64)
                fprintf(stderr, "%.17g\n", v->number);
            else if (v->op == JIT_FIELD || v->op == OP_put_field)
                fprintf(stderr, "%s slot=%d atom=%u offset=%d\n",
                        v->op == JIT_FIELD ? "get_field" : "put_field",
                        g->fields[v->imm].receiver, g->fields[v->imm].atom,
                        g->fields[v->imm].layouts[0].offset);
            else if (v->op == JIT_PHI || v->op == JIT_CONST)
                fprintf(stderr, "%s %d\n", v->op == JIT_PHI ? "phi" : "i32",
                        v->imm);
            else if (v->op == OP_get_length || v->op == OP_get_array_el ||
                     v->op == OP_get_array_el2 || v->op == OP_put_array_el)
                fprintf(stderr, "%s slot=%d index=v%d value=v%d exit=%d\n",
                        short_opcode_info(v->op).name, v->imm, v->lhs, v->rhs, v->exit_id);
            else
                fprintf(stderr, "%s v%d v%d exit=%d\n",
                        short_opcode_info(v->op).name, v->lhs, v->rhs, v->exit_id);
        }
        for (j = 0; j < block->successors; j++) {
            int dest = block->target[j];
            fprintf(stderr, "    -> %s%d\n", dest < 0 ? "exit" : "B", dest < 0 ? ~dest : dest);
        }
    }
}
#endif

/* Bound entry retries by an early return and the first loop header.
   Edges into an omitted suffix retain the original VM snapshots. */
static int jit_prefix_end(const JSFunctionBytecode *b, int header)
{
    const uint8_t *bc = b->byte_code_buf;
    int limit = min_int(b->byte_code_len - 1, header + 192);
    int end = 0;
    for (int pc = header; pc < limit;) {
        int op = bc[pc];
        if (op >= OP_COUNT || !short_opcode_info(op).size)
            break;
        pc += short_opcode_info(op).size;
        if (op == OP_return || op == OP_return_undef)
            end = pc;
    }
    return end;
}

/* A standalone entry has to check the receiver, the descriptor and
   the numeric tag before using a field. Short leaf bodies can have less
   work than these guards. In a caller they can be shared or hoisted. */
static bool jit_worth_entry(const JITGraph *g)
{
    if (g->block_count != 1 || g->backedge_count || g->partial ||
        g->path_count || g->recipe_count || g->inline_count || g->direct_count)
        return true;
    int reads = 0;
    for (int i = 0; i < g->field_count; i++)
        reads += g->fields[i].read;
    return reads < 2 || g->value_count - g->slot_count > 3 * reads;
}

static bool jit_compile(JSRuntime *rt, JSFunctionBytecode *b, JSStackFrame *sf,
                        JITSite *site, uint64_t widen)
{
    JITGraph *g = NULL;
    JITCode *code = NULL;
    JITCode *children = NULL;
    size_t child_bytes = 0;
    int end = widen ? site->code->end : site->end;
    int retry = 0, prefix = 0;
    int i;
    uint64_t start = jit_now(), skips = rt->jit_stats.budget_skips;
    if (!rt->jit_compile_budget || !rt->jit_cache_limit) {
        rt->jit_stats.budget_skips++;
        site->cooldown = 32;
        return false;
    }
    if (rt->jit_compile_budget != UINT32_MAX)
        rt->jit_compile_budget--;
    rt->jit_stats.compile_attempts++;
    site->busy = true;
    if (js_check_stack_overflow(rt, 16384))
        goto fail;
    g = js_malloc_rt(rt, sizeof(*g));
    if (!g)
        goto fail;
build:
    jit_reset_graph(g);
    g->rt = rt;
    g->realm = b->realm;
    g->header = site->header;
    g->end = end;
    g->partial = end != site->end;
    g->function = site->function;
    if (!jit_scan(g, b))
        goto unsupported;
    for (i = 0; i < g->slot_count; i++) {
        int slot = g->slot[i];
        if (slot >= JIT_CLOSURE) {
            JSValue binding = jit_input(sf, slot);
            if (slot < JIT_GLOBAL && JS_IsNumber(binding)) {
                g->input[i] = JS_VALUE_GET_TAG(binding) == JS_TAG_INT ? JIT_I32 : JIT_F64;
            } else if (JS_IsObject(binding) &&
                (JS_VALUE_GET_OBJ(binding)->class_id == JS_CLASS_BYTECODE_FUNCTION ||
                 JS_VALUE_GET_OBJ(binding)->class_id == JS_CLASS_C_FUNCTION ||
                 (JS_VALUE_GET_OBJ(binding)->class_id == JS_CLASS_OBJECT &&
                  !JS_VALUE_GET_OBJ(binding)->is_exotic))) {
                g->input[i] = JIT_REF;
            } else {
                g->input[i] = JIT_UNDEF; // leave before this lookup
            }
        } else if (g->function && slot < JIT_ARG && slot + 1 != site->this_slot) {
            g->input[i] = JIT_UNDEF; // before any local initialization
        } else if (g->function && slot >= JIT_ARG && JS_IsUndefined(jit_input(sf, slot))) {
            /* Distinguish an observed undefined argument from an unknown
               binding which must exit before its first use. */
            g->input[i] = JIT_UNDEF;
            g->receivers.undefined_args |= UINT64_C(1) << i;
        } else if (!g->function && slot < JIT_ARG && JS_IsUndefined(jit_input(sf, slot))) {
            g->input[i] = JIT_UNDEF; // cold OSR paths may have untouched var slots
        } else if (widen) {
            assert(site->code->slot[i] == slot);
            g->input[i] = (widen & (UINT64_C(1) << i)) ? JIT_F64 : site->code->input[i];
        } else if (!jit_input_type(jit_input(sf, slot), &g->input[i])) {
            if (g->function && slot >= JIT_ARG) {
                if (!retry)
                    retry = slot + 1;
                JSValue arg = jit_input(sf, slot);
                if (JS_IsObject(arg) && JS_VALUE_GET_OBJ(arg)->class_id == JS_CLASS_PROXY) {
                    g->input[i] = JIT_REF; // requires proof after SSA construction
                } else {
                    g->input[i] = JIT_UNDEF; // exit before reading this argument
                    continue;
                }
            } else {
                rt->jit_stats.guard_misses++;
                site->retry_slot = slot + 1;
                goto done;
            }
        }
        if (g->input[i] == JIT_REF) {
            JSValue v = jit_input(sf, slot);
            if (JS_VALUE_GET_TAG(v) == JS_TAG_STRING) {
                g->receivers.classes[i] = JS_CLASS_STRING;
                continue;
            }
            JSObject *p = JS_VALUE_GET_OBJ(v);
            g->receivers.classes[i] = p->class_id;
            g->objects[i] = p;
            if (!g->function && ((g->assigned | g->mutable_args) & (UINT64_C(1) << i)) &&
                p->class_id == JS_CLASS_OBJECT) {
                /* A single local may follow an arbitrary chain or dense
                   array. For coordinated local cursors, use the same
                   shape-checked walk and parallel restoration as arguments. */
                if (!g->mutable_args && !g->walk_mask && !g->cursor) {
                    g->cursor = i + 1;
                } else {
                    if (g->cursor) {
                        g->walk_mask |= UINT64_C(1) << (g->cursor - 1);
                        g->cursor = 0;
                    }
                    g->walk_mask |= UINT64_C(1) << i;
                }
            }
        }
    }
    if (!g->function && (g->mutable_args & ~g->walk_mask))
        goto unsupported;
    /* Moving object cursors refresh their shape witnesses at the outer
       header only. Do not reuse those witnesses for a distinct loop. */
    if (!g->function && g->inner_loop && (g->cursor || g->walk_mask))
        goto unsupported;
    jit_local_liveness(g, b);
    /* Do not specialize a dead OSR input on the previous iteration's
       scratch type. Only non-owning primitives can be discarded. */
    if (!g->function && g->blocks[0].dead) {
        for (i = 0; i < g->slot_count; i++)
            if (g->blocks[0].dead & (UINT64_C(1) << i))
                g->input[i] = JIT_UNDEF;
    }
    bool built = jit_build_ssa(g, b);
    /* A transient allocation failure in an inline candidate does not
       imply that the enclosing bytecode is permanently unsupported. */
    if (g->allocation_failed)
        goto fail;
    if (!built)
        goto unsupported;
    if (g->function && !widen && !jit_worth_entry(g))
        goto reject;
    for (i = 0; i < g->slot_count; i++) {
        if (g->receivers.classes[i] == JS_CLASS_PROXY &&
            !(g->receivers.probe_mask & (UINT64_C(1) << i)))
            goto unsupported;
        if (!g->partial && !g->callback_count && g->receivers.classes[i] == JS_CLASS_BYTECODE_FUNCTION && !g->targets[i])
            goto unsupported;
    }
#ifdef ENABLE_DUMPS
    if (check_dump_flag(rt, JS_DUMP_JIT))
        jit_dump_ssa(g, site);
#endif
    /* Each call site owns a specialized native child. No code pointer
       outlives the caller's mapping or depends on another site's GC. */
    for (i = 0; i < g->direct_count; i++) {
        JITCall *call = &g->calls[i];
        call->child = jit_emit(rt, call->graph);
        if (!call->child)
            goto fail;
        call->child->sibling = children;
        children = call->child;
        child_bytes += children->bytes;
    }
    code = jit_emit(rt, g);
    if (!code)
        goto fail;
    code->children = children;
    children = NULL;
    code->bytes += child_bytes;
    if (site->code) {
        code->failed_widen = site->code->failed_widen;
        jit_free_code(rt, site->code);
    }
    site->code = code;
    /* These entry graphs cannot allocate or call out. All normal
       guards and side exits still apply, including native child polls. */
    site->leaf = site->function && !b->var_count && !g->partial && !g->mutable_args &&
                 !g->recipe_count && !g->has_store && !g->writes_elements && !g->backedge_count;
    site->mutable_args = g->walk_mask ? 0 : g->mutable_args;
    for (i = 0; i < g->dependency_count; i++)
        rt->jit_stats.deep_inline_sites += g->dependencies[i].target != 0;
    rt->jit_stats.virtual_argument_sites += g->virtual_argument_sites;
    rt->jit_stats.object_sites += g->recipe_count - g->slice_count;
    rt->jit_stats.slice_sites += g->slice_count;
    rt->jit_stats.compiled++;
    rt->jit_stats.inline_sites += g->inline_count;
    rt->jit_stats.block_inline_sites += g->block_inline_count;
    rt->jit_stats.direct_sites += g->direct_count;
    rt->jit_stats.function_compiled += site->function;
    rt->jit_stats.partial_compiled += code->partial;
    rt->jit_stats.float_loops += g->has_float;
    rt->jit_stats.array_loops += g->has_array;
    rt->jit_stats.typed_loops += g->has_typed;
    rt->jit_stats.shape_loops += g->field_count != 0;
    rt->jit_stats.store_loops += g->has_store;
    rt->jit_stats.code_bytes += code->bytes;
    rt->jit_stats.active_code_bytes += code->bytes;
    if (rt->jit_stats.peak_code_bytes < rt->jit_stats.active_code_bytes)
        rt->jit_stats.peak_code_bytes = rt->jit_stats.active_code_bytes;
    goto done;
unsupported:
    if (!widen && site->function && end == site->end &&
        (prefix = jit_prefix_end(b, site->header)) != 0) {
        /* When the initial scan found a loop, try its whole preheader
           before falling back to the smaller early-return region. */
        end = prefix;
        for (int i = 0; i < JIT_MAX_BYTES; i++) {
            if ((g->leader[i] & 2) && g->boundary[i]) {
                end = max_int(prefix, site->header + i);
                break;
            }
        }
    } else if (prefix && end > prefix) {
        end = prefix;
    } else {
        end = 0;
    }
    if (end) {
        jit_clear_calls(g);
        goto build;
    }
    if (retry) {
        site->retry_slot = retry;
        rt->jit_stats.guard_misses++;
        goto done;
    }
    rt->jit_stats.unsupported++;
    goto reject;
fail:
    if (rt->jit_stats.budget_skips != skips) {
        site->cooldown = 32;
        goto done;
    }
    rt->jit_stats.compile_failures++;
    site->cooldown = 32;
    goto done;
reject:
    if (site->code)
        site->code->failed_widen |= widen;
    else
        site->rejected = true;
done:
    site->busy = false;
    jit_release_code(rt, children);
    if (g)
        jit_clear_calls(g);
    js_free_rt(rt, g);
    rt->jit_stats.compile_ns += jit_now() - start;
    return code != NULL;
}

static JITResume jit_run(JSContext *ctx, JSFunctionBytecode *b,
                         JSStackFrame *sf, JSValue *stack, JITSite *site, bool private_args);

/* A guard miss avoids native execution and reconstruction, so give it
   half the weight of a side exit. Periodically probe for a phase change. */
static void jit_backoff(JITSite *site, bool ran)
{
    site->early_exits = min_int(16, site->early_exits + (ran ? 2 : 1));
    if (site->early_exits >= 8)
        site->cooldown = 1u << (site->early_exits / 2);
}

/* QuickJS puts a method receiver into a local at the start of a function.
   With an object receiver this prologue needs no boxing or global lookup.
   Bind the input once, just like an argument, before building the graph. */
static void jit_method_prologue(JITSite *site, const JSFunctionBytecode *b)
{
    const uint8_t *bc = b->byte_code_buf;
    int slot;
    if (b->byte_code_len < 3 || bc[0] != OP_push_this)
        return;
    if (bc[1] >= OP_put_loc0 && bc[1] <= OP_put_loc3)
        slot = bc[1] - OP_put_loc0;
    else if (bc[1] == OP_put_loc8 && b->byte_code_len >= 4)
        slot = bc[2];
    else if (bc[1] == OP_put_loc && b->byte_code_len >= 5)
        slot = get_u16(bc + 2);
    else
        return;
    if (slot < b->var_count) {
        site->this_slot = slot + 1;
        site->header = 1 + short_opcode_info(bc[1]).size;
    }
}

static no_inline JITSite *jit_new_function_site(JSRuntime *rt, JSFunctionBytecode *b, JSStackFrame *sf)
{
    JITSite *site = js_mallocz_rt(rt, sizeof(*site));
    if (site) {
        b->jit_function = site;
        site->end = b->byte_code_len;
        site->function = true;
        jit_method_prologue(site, b);
        jit_observe(rt, site, b, sf);
    }
    return site;
}

static inline JITResume jit_function_entry(JSContext *ctx, JSFunctionBytecode *b,
                                              JSStackFrame *sf, JSValue *stack,
                                              JSValueConst this_obj, bool private_args)
{
    JITSite *site = b->jit_function;
    if (unlikely(!site)) {
        site = jit_new_function_site(ctx->rt, b, sf);
        if (!site)
            return (JITResume){0, 0, JIT_SKIP};
    }
    if (unlikely(site->this_slot)) {
        int slot = site->this_slot - 1;
        JITResume resume;
        if (!JS_IsObject(this_obj))
            return (JITResume){0, 0, JIT_SKIP};
        /* The caller owns this_obj throughout native execution. A
           side exit transfers an additional reference to the VM local. */
        sf->var_buf[slot] = unsafe_unconst(this_obj);
        resume = jit_run(ctx, b, sf, stack, site, private_args);
        if (resume.pc >= 0)
            sf->var_buf[slot] = js_dup(this_obj);
        return resume;
    }
    return jit_run(ctx, b, sf, stack, site, private_args);
}

static no_inline JITResume jit_backedge(JSContext *ctx, JSFunctionBytecode *b,
                                      JSStackFrame *sf, JSValue *stack,
                                      int header, int end)
{
    JITResume skip = {header, 0, JIT_SKIP};
    JSRuntime *rt = ctx->rt;
    JITSite *site, **link;
    int count = 0;
    if (b->func_kind != JS_FUNC_NORMAL || b->var_ref_count ||
        sf->is_constructor || check_dump_flag(rt, JS_DUMP_BYTECODE_STEP))
        return skip;
    for (link = &b->jit_loops; (site = *link) != NULL; link = &site->next) {
        if (site->header == header && site->end == end)
            break;
        count++;
    }
    if (!site) {
        if (count >= 16 || end - header > JIT_MAX_BYTES) {
            rt->jit_stats.unsupported++;
            return skip;
        }
        site = js_mallocz_rt(rt, sizeof(*site));
        if (!site)
            return skip;
        site->header = header;
        site->end = end;
        site->next = b->jit_loops;
        b->jit_loops = site;
    } else if (link != &b->jit_loops) {
        *link = site->next;
        site->next = b->jit_loops;
        b->jit_loops = site;
    }
    if (site->rejected && rt->jit_mode == JS_JIT_ON)
        return skip;
    if (site->cooldown && rt->jit_mode == JS_JIT_ON) {
        site->cooldown--;
        rt->jit_stats.hot_path_skips++;
        /* Empty-loop backoff counts backedges, not activations. A single
           long trip after many short trips must be able to re-enter. */
        if (site->early_exits)
            return (JITResume){header, 0, JIT_DISPATCH};
        return skip;
    }
    if (site->heat < UINT32_MAX)
        site->heat++;
    if (!(site->heat & (site->heat - 1)) || site->heat == rt->jit_threshold)
        jit_observe(rt, site, b, sf);
    if (rt->jit_mode == JS_JIT_PROFILE || site->heat < rt->jit_threshold)
        return (JITResume){header, 0, JIT_DISPATCH};
    return jit_run(ctx, b, sf, stack, site, false);
}

static inline JSValue jit_box(const JITFrame *frame, const JITExit *exit, int i)
{
    if (exit->restore[i] == JIT_F64)
        return js_number(frame->slots[i].f64);
    if (exit->restore[i] == JIT_BOOL)
        return js_bool(frame->slots[i].i32);
    if (exit->restore[i] == JIT_UNDEF)
        return JS_UNDEFINED;
    return js_int32(frame->slots[i].i32);
}

static JSObject *jit_method_target(JSStackFrame *sf, JITFrame *frame, const JITMethod *m)
{
    if (m->intrinsic == JIT_BUILTIN_CHAR_CODE || m->intrinsic == JIT_BUILTIN_SLICE)
        return jit_string_target(JS_VALUE_GET_OBJ(sf->cur_func)->u.func.function_bytecode->realm, m->atom);
    return jit_lookup_method(frame->refs[m->receiver], m->atom);
}

/* Resolve only after all root targets have passed their guards. Each
   parent has the bytecode (and capture layout) used at compile time. */
static no_inline bool jit_check_dependencies(JSStackFrame *sf, JITFrame *frame, JITCode *code)
{
    JSObject *checked[JIT_MAX_CALLS];
    for (int i = 0; i < code->dependency_count; i++) {
        const JITDependency *dep = &code->dependencies[i];
        JSObject *fn;
        if (dep->owner < 0)
            fn = checked[~dep->owner];
        else if (dep->owner >= JIT_METHOD_BASE)
            fn = jit_method_target(sf, frame, &code->methods[dep->owner - JIT_METHOD_BASE]);
        else
            fn = JS_VALUE_GET_OBJ(jit_input(sf, code->slot[dep->owner]));
        if (!dep->target) {
            JSVarRef *ref = fn->u.func.var_refs[dep->slot - JIT_CLOSURE];
            if (!ref->is_detached ||
                !js_arith_to_float64(*ref->pvalue, &frame->slots[JIT_METHOD_BASE + i].f64))
                return false;
            continue;
        }
        JSValue helper = jit_binding(fn, dep->slot);
        if (!JS_IsObject(helper) || JS_VALUE_GET_OBJ(helper)->class_id != JS_CLASS_BYTECODE_FUNCTION ||
            JS_VALUE_GET_OBJ(helper)->u.func.function_bytecode->jit_id != dep->target)
            return false;
        checked[i] = JS_VALUE_GET_OBJ(helper);
    }
    return true;
}

/* Pending method calls can also exit during argument evaluation. No
   callback or descriptor change can occur between lookup and reboxing. */
static JSValue jit_restore_ref(JSStackFrame *sf, JITCode *code, JITFrame *frame, int slot)
{
    if (slot == JIT_MAX_REFS)
        return js_dup(frame->materialized);
    if (slot + 1 == code->cursor || (slot < JIT_PATH_BASE && (code->walk_mask & (UINT64_C(1) << slot))))
        return js_dup(JS_MKPTR(JS_TAG_OBJECT, frame->refs[slot]));
    if (slot < JIT_PATH_BASE)
        return js_dup(jit_input(sf, code->slot[slot]));
    if (slot < JIT_METHOD_BASE) {
        int tag = code->receivers.classes[slot] == JS_CLASS_STRING ? JS_TAG_STRING : JS_TAG_OBJECT;
        return js_dup(JS_MKPTR(tag, frame->refs[slot]));
    }
    JSObject *p = slot < JIT_ELEMENT_BASE ?
        jit_method_target(sf, frame, &code->methods[slot - JIT_METHOD_BASE]) :
        frame->elements[slot - JIT_ELEMENT_BASE];
    assert(p);
    return js_dup(JS_MKPTR(JS_TAG_OBJECT, p));
}

static inline JSValue jit_recover(JSStackFrame *sf, JITCode *code, JITFrame *frame,
                                  const JITExit *exit, int i)
{
    int tag = exit->restore[i];
    if (unlikely(tag >= JIT_SAVED_REF))
        return jit_restore_ref(sf, code, frame, tag - JIT_SAVED_REF);
    return jit_box(frame, exit, i);
}

typedef struct {
    JSContext *ctx;
    JSStackFrame *sf;
    JSValue *stack;
    JITCode *code;
    JITResume resume;
} JITContinuation;

static sljit_sw SLJIT_FUNC jit_callback(JITFrame *frame, sljit_sw index)
{
    JITContinuation *k = frame->caller;
    JSContext *ctx = k->ctx;
    JSStackFrame *sf = k->sf;
    JITCode *code = k->code;
    const JITExit *exit = &code->exits[index];
    JSFunctionBytecode *b = JS_VALUE_GET_OBJ(sf->cur_func)->u.func.function_bytecode;
    int argc = exit->extra, prefix = exit->depth - argc - 1;
    JSValue *fn = k->stack + prefix;
    int result = code->slot_count + prefix;
    int callee = exit->restore[result] - JIT_SAVED_REF;
    int target = code->slot[callee];
    int next = exit->pc + short_opcode_info(b->byte_code_buf[exit->pc]).size;
    /* References in non-captured, unassigned slots are already rooted.
       The stack needs its own references, including the live prefix. */
    for (int i = 0; i < code->slot_count; i++) {
        if (code->slot[i] < JIT_ARG && code->input[i] != JIT_REF) {
            sf->var_buf[code->slot[i]] = (exit->uninitialized & (UINT64_C(1) << i)) ?
                JS_UNINITIALIZED : jit_box(frame, exit, i);
        }
    }
    /* The graph admits no paths, recipes or moving references. The
       sole external binding is the validated call target. Borrow its
       entry witness until the call, then check the binding again. */
    for (int i = 0; i < exit->depth; i++) {
        int slot = code->slot_count + i;
        int ref = exit->restore[slot] - JIT_SAVED_REF;
        if (ref < 0) {
            k->stack[i] = jit_box(frame, exit, slot);
        } else {
            assert(ref < code->slot_count);
            JSValue v = ref == callee ? JS_MKPTR(JS_TAG_OBJECT, frame->refs[ref]) :
                jit_frame_input(sf, code->slot[ref]);
            k->stack[i] = js_dup(v);
        }
    }
    uintptr_t identity = (uintptr_t)JS_VALUE_GET_OBJ(*fn);
    sf->cur_pc = b->byte_code_buf + next;
    ctx->interrupt_counter = frame->budget;
    ctx->rt->jit_stats.runtime_calls++;
    JSValue ret = js_call_ordinary(ctx, *fn, JS_UNDEFINED, argc, vc(fn + 1), 0);
    if (unlikely(JS_IsException(ret))) {
        frame->budget = ctx->interrupt_counter;
        ctx->rt->jit_stats.runtime_errors++;
        k->resume = (JITResume){next, exit->depth, JIT_THROW};
        return 1;
    }
    for (int i = 0; i <= argc; i++)
        JS_FreeValue(ctx, fn[i]);
    bool valid = true;
    if (target >= JIT_CLOSURE) {
        JSValue current = jit_input(sf, target);
        valid = JS_IsObject(current) && (uintptr_t)JS_VALUE_GET_OBJ(current) == identity &&
                JS_VALUE_GET_OBJ(current)->class_id == code->receivers.classes[callee];
        if (valid)
            frame->refs[callee] = JS_VALUE_GET_OBJ(current);
    }
    frame->budget = ctx->interrupt_counter;
    /* A following drop consumes any immediate. Owned results still
       go to the VM so its finalizers run at the original instruction. */
    if (unlikely(!valid || ctx->rt->jit_mode != JS_JIT_ON ||
                 ctx->rt->jit_mapped > ctx->rt->jit_cache_limit ||
                 check_dump_flag(ctx->rt, JS_DUMP_BYTECODE_STEP) ||
                 (exit->discard ? JS_VALUE_HAS_REF_COUNT(ret) :
                  !js_arith_to_float64(ret, &frame->slots[result].f64)))) {
        *fn = ret;
        k->resume = (JITResume){next, prefix + 1, JIT_DISPATCH};
        return 1;
    }
    for (int i = 0; i < prefix; i++)
        JS_FreeValue(ctx, k->stack[i]);
    return 0;
}

/* All operands, including earlier field values, are spilled by the
   originating snapshot. Consume them in object literal evaluation order.
   The bytecode still owns each name. The object has never escaped. */
static no_inline JSValue jit_materialize(JSContext *ctx, JSStackFrame *sf, JITCode *code,
                                          JITFrame *frame, const JITExit *exit)
{
    JITRecipe *r = &code->recipes[exit->recipe - 1];
    int base = code->slot_count + exit->depth;
    if (r->source) {
        JSValue str = js_sub_string(ctx, frame->refs[r->source - 1],
                                    frame->slots[base].i32, frame->slots[base + 1].i32);
        if (!JS_IsException(str))
            ctx->rt->jit_stats.slices_created++;
        return str;
    }
    /* A shared hashed shape is copy-on-write. A side exit during
       initialization may need only a prefix of its properties. */
    JSShape *sh = r->shape;
    bool reuse = sh && sh->prop_count == exit->extra &&
                 sh->proto == object_or_null(ctx->class_proto[JS_CLASS_OBJECT]);
    JSValue obj = reuse ? JS_NewObjectFromShape(ctx, js_dup_shape(sh), JS_CLASS_OBJECT, NULL)
                        : JS_NewObject(ctx);
    if (JS_IsException(obj))
        return obj;
    JSObject *p = JS_VALUE_GET_OBJ(obj);
    for (int i = 0; i < exit->extra; i++) {
        JSValue value = jit_recover(sf, code, frame, exit, base + i);
        if (reuse) {
            /* No host calls or allocation between creation and filling. */
            p->prop[i].u.value = value;
        } else if (JS_DefinePropertyValue(ctx, obj, r->names[i], value,
                                          JS_PROP_C_W_E | JS_PROP_THROW) < 0) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
    }
    /* Keep one complete layout per literal. Duplicate names reduce
       prop_count and must keep ordinary property definition semantics. */
    if (!r->shape && exit->extra && p->shape->is_hashed && p->shape->prop_count == exit->extra &&
        (exit->extra == JIT_MAX_INITIALIZERS || !r->names[exit->extra]))
        r->shape = js_dup_shape(p->shape);
    ctx->rt->jit_stats.objects_created++;
    return obj;
}

/* Alternating comparators are common in selection and sorting loops.
   Keep at most two independent OSR versions and check all guards again
   after switching. Never discard an installed version on a bad target. */
static no_inline bool jit_switch_target(JSRuntime *rt, JSFunctionBytecode *b, JSStackFrame *sf,
                                        JITSite *site, int slot, JSObject *fn)
{
    if (site->function)
        return false;
    if (!site->tried_alternate) {
        JITSite trial = { .header = site->header, .end = site->end };
        site->tried_alternate = true;
        site->busy = true;
        bool ok = jit_compile(rt, b, sf, &trial, 0);
        site->busy = false;
        if (!ok)
            return false;
        site->alternate = trial.code;
    }
    JITCode *alt = site->alternate;
    if (!alt || !alt->targets || slot >= alt->slot_count || !alt->targets[slot] ||
        alt->targets[slot] != fn->u.func.function_bytecode->jit_id)
        return false;
    site->alternate = site->code;
    site->code = alt;
    return true;
}

/* Replacing the only reference to a node can release the rest of a chain.
   Duplicate every live destination before releasing any of the old roots.
   OSR uses the same writable arg_buf slots as the interpreter's set_arg. */
static no_inline void jit_restore_walk(JSContext *ctx, JSStackFrame *sf, JITFrame *frame,
                                       JITCode *code, JITExit *exit)
{
    JSValue previous[JIT_MAX_SLOTS];
    int n = 0;
    for (int i = 0; i < code->slot_count; i++) {
        if (!(code->walk_mask & (UINT64_C(1) << i)))
            continue;
        int slot = code->slot[i];
        JSValue *dest = slot < JIT_ARG ? sf->var_buf + slot : sf->arg_buf + (slot - JIT_ARG);
        assert(exit->restore[i] >= JIT_SAVED_REF);
        previous[n++] = *dest;
        *dest = jit_recover(sf, code, frame, exit, i);
    }
    for (int i = 0; i < n; i++)
        JS_FreeValue(ctx, previous[i]);
}

/* Keep uncommon path, method and captured binding checks out of the
   slot loop. Every guard in this group still runs on each native entry. */
static no_inline bool jit_guard_dependencies(JSContext *ctx, JSStackFrame *sf, JITFrame *frame,
                                              JITCode *code)
{
    JSRuntime *rt = ctx->rt;
    int i;
    if (code->walk_mask) {
        frame->walk_shape = NULL;
        for (i = 0; i < code->slot_count; i++) {
            if (code->walk_mask & (UINT64_C(1) << i)) {
                JSObject *obj = frame->refs[i];
                if (frame->walk_shape && frame->walk_shape != obj->shape)
                    return false;
                frame->walk_shape = obj->shape;
            }
        }
    }
    for (i = 0; i < code->path_count; i++) {
        JITPath *path = &code->paths[i];
        int slot = JIT_PATH_BASE + i;
        JSObject *owner = frame->refs[path->receiver];
        JSValue v = jit_own_ref(owner, path);
        if (path->boolean) {
            if (!JS_IsBool(v) || JS_VALUE_GET_BOOL(v) + 1 != path->boolean)
                return false;
            continue;
        }
        if (code->walk_mask) {
            if (!JS_IsObject(v) || JS_VALUE_GET_OBJ(v)->shape != frame->walk_shape ||
                code->receivers.classes[slot] != JS_CLASS_OBJECT)
                return false;
            frame->path_offsets[i] = path->offset * sizeof(JSProperty);
        }
        if (code->cursor == path->receiver + 1 && JS_IsObject(v)) {
            frame->link_offset = path->offset * sizeof(JSProperty);
        }
        if (!jit_unpack_ref(ctx, frame, code->receivers.classes[slot], slot, v)) {
            rt->jit_stats.shape_misses++;
            return false;
        }
    }
    if ((code->inline_char_code && !jit_string_target(ctx, JS_ATOM_charCodeAt)) ||
        (code->inline_slice && !jit_string_target(ctx, JS_ATOM_slice))) {
        rt->jit_stats.method_misses++;
        rt->jit_stats.call_misses++;
        return false;
    }
    for (i = 0; i < code->method_count; i++) {
        JITMethod *m = &code->methods[i];
        JSObject *fn = jit_method_target(sf, frame, m);
        if (!fn || (m->intrinsic ? (m->intrinsic != JIT_BUILTIN_CHAR_CODE &&
                                     m->intrinsic != JIT_BUILTIN_SLICE &&
                                     jit_method_kind(ctx, frame->refs[m->receiver], fn) != m->intrinsic) :
            fn->class_id != JS_CLASS_BYTECODE_FUNCTION ||
            fn->u.func.function_bytecode->jit_id != m->target)) {
            rt->jit_stats.method_misses++;
            rt->jit_stats.call_misses++;
            return false;
        }
    }
    if (code->dependency_count && !jit_check_dependencies(sf, frame, code)) {
        rt->jit_stats.call_misses++;
        return false;
    }
    return true;
}

/* The entry stub and OSR share feedback, guards, exits and reboxing.
   A complete return goes directly to the caller. */
static JITResume jit_run(JSContext *ctx, JSFunctionBytecode *b,
                         JSStackFrame *sf, JSValue *stack, JITSite *site, bool private_args)
{
    JITResume skip = {site->header, 0, JIT_SKIP};
    JSRuntime *rt = ctx->rt;
    JITFrame frame;
    JITCode *code;
    JITEntry entry;
    JITExit *exit;
    uint64_t widen = 0;
    bool switched = false;
    int i;
    if (unlikely(site->busy))
        return skip;
    if (unlikely(site->retry_slot)) {
        JITType type;
        if (!jit_input_type(jit_input(sf, site->retry_slot - 1), &type))
            return skip;
        site->retry_slot = 0;
        jit_observe(rt, site, b, sf);
    }
    if (unlikely(!site->code) && !jit_compile(rt, b, sf, site, 0))
        return skip;
unpack:
    jit_touch_site(rt, site);
    /* The compilation that first discovers a parameter store may have
       borrowed argv. Start this version at the next private activation. */
    if (unlikely(site->mutable_args && !private_args))
        return skip;
    code = site->code;
    if (unlikely(js_check_stack_overflow(rt, code->targets || code->callback ? 8192 : 4096)))
        return skip;
    for (i = 0; i < code->slot_count; i++) {
        if (unlikely(code->input[i] == JIT_UNDEF)) {
            if (code->dead_inputs & (UINT64_C(1) << i)) {
                JSValue value = jit_input(sf, code->slot[i]);
                if (!JS_IsUndefined(value) && !JS_IsNumber(value) && !JS_IsBool(value))
                    goto miss;
                continue;
            }
            if (((!site->function && code->slot[i] < JIT_ARG) ||
                 (code->receivers.undefined_args & (UINT64_C(1) << i))) &&
                !JS_IsUndefined(jit_input(sf, code->slot[i])))
                goto miss;
            continue;
        }
        JSValue v = jit_input(sf, code->slot[i]);
        if (code->input[i] == JIT_REF) {
            JSClassID cls = code->receivers.classes[i];
            if (unlikely(code->receivers.probe_mask & (UINT64_C(1) << i))) {
                /* A branch phi may have folded this reference to true
                   before the probe-only use analysis. Preserve the same
                   truthiness guard as jit_unpack_ref for both classes. */
                if (!JS_IsObject(v))
                    goto miss;
                JSObject *obj = JS_VALUE_GET_OBJ(v);
                if (!js_can_probe_keys(obj) || obj->is_HTMLDDA)
                    goto miss;
                frame.refs[i] = obj;
                continue;
            }
            if (unlikely(cls == JS_CLASS_BYTECODE_FUNCTION)) {
                if (!JS_IsObject(v) || JS_VALUE_GET_OBJ(v)->class_id != JS_CLASS_BYTECODE_FUNCTION ||
                    (code->targets && code->targets[i] &&
                     JS_VALUE_GET_OBJ(v)->u.func.function_bytecode->jit_id != code->targets[i])) {
                    if (!switched && JS_IsObject(v) &&
                        JS_VALUE_GET_OBJ(v)->class_id == JS_CLASS_BYTECODE_FUNCTION &&
                        jit_switch_target(rt, b, sf, site, i, JS_VALUE_GET_OBJ(v))) {
                        switched = true;
                        widen = 0;
                        goto unpack;
                    }
                    rt->jit_stats.call_misses++;
                    goto miss;
                }
                frame.refs[i] = JS_VALUE_GET_OBJ(v);
                continue;
            }
            if (likely(cls == JS_CLASS_OBJECT || cls == JS_CLASS_ARRAY ||
                       cls == JS_CLASS_STRING || cls == JS_CLASS_C_FUNCTION)) {
                if (!jit_unpack_ref(ctx, &frame, cls, i, v)) {
                    if (code->field_count || code->path_count)
                        rt->jit_stats.shape_misses++;
                    goto miss;
                }
            } else if (!jit_unpack_view(&frame, &code->receivers, i, v)) {
                goto miss;
            }
        } else if (code->input[i] == JIT_F64) {
            if (!js_arith_to_float64(v, &frame.slots[i].f64))
                goto miss;
        } else if (code->input[i] == JIT_BOOL) {
            if (!JS_IsBool(v))
                goto miss;
            frame.slots[i].i32 = JS_VALUE_GET_BOOL(v);
        } else if (JS_VALUE_GET_TAG(v) == JS_TAG_INT) {
            frame.slots[i].i32 = JS_VALUE_GET_INT(v);
        } else if (JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(v))) {
            widen |= UINT64_C(1) << i;
        } else {
            goto miss;
        }
    }
#ifdef CONFIG_JIT_TDZ_CURSOR
    /* Recheck on every entry, including after a poll. If the VM owns the
       last reference, its release may run finalizers at the declaration.
       Later native iterations borrow only from the unchanged dense array. */
    if (code->tdz_cursor && JS_REF_COUNT(frame.refs[code->cursor - 1]) <= 1)
        goto miss;
#endif
    if (unlikely(code->has_aux_guards) && !jit_guard_dependencies(ctx, sf, &frame, code))
        goto miss;
    /* Resolve callback identity before its field guards. Two versions
       can read disjoint property sets from their arguments. */
    if (code->field_count && !jit_unpack_fields(rt, &frame, code)) {
        rt->jit_stats.shape_misses++;
        goto miss;
    }
    /* Repeated numeric misses can upgrade the installed site. Never
       narrow a slot again, or discard good code on a failed attempt
       (e.g. an integer index used by an array access). */
    if (unlikely(widen)) {
        rt->jit_stats.guard_misses++;
        if (widen & code->failed_widen)
            return skip;
        if (!(widen & code->float_misses)) {
            code->float_misses |= widen;
            return skip;
        }
        if (rt->current_stack_frame != sf) {
            site->leaf = false; // compile only after linking a real frame
            return skip;
        }
        if (!jit_compile(rt, b, sf, site, widen))
            return skip;
        widen = 0;
        goto unpack;
    }
    frame.budget = ctx->interrupt_counter;
    frame.string_ops = frame.nested_reads = 0;
    if (unlikely(code->targets)) {
        frame.direct_calls = frame.inlined_calls = frame.unboxed_args = 0;
        frame.block_inlined_calls = frame.method_calls = frame.object_calls = frame.intrinsic_calls = 0;
        frame.string_inlined_calls = frame.nested_inlined_calls = frame.elided_allocations = 0;
    }
    rt->jit_stats.entries++;
    _Static_assert(sizeof(entry) == sizeof(code->entry), "unexpected function pointer size");
    memcpy(&entry, &code->entry, sizeof(entry));
    if (unlikely(code->callback)) {
        JITContinuation state = {ctx, sf, stack, code, {0}};
        frame.caller = &state;
        site->busy = true; // pin the mapping across recursion and cache eviction
        exit = &code->exits[entry(&frame)];
        site->busy = false;
        if (exit->kind == JIT_COMMITTED) {
            rt->jit_stats.iterations += frame.iterations;
            rt->jit_stats.call_exits++;
            if (!frame.iterations)
                jit_backoff(site, true);
            if (rt->jit_mapped > rt->jit_cache_limit)
                jit_make_room(rt, 0);
            return state.resume;
        }
    } else {
        exit = &code->exits[entry(&frame)];
    }
    if (unlikely(exit->pending_store)) {
        int index = exit->pending_store - 1;
        int source = code->fields[index].string_source - 1;
        JSValue value = JS_MKPTR(JS_TAG_STRING, frame.refs[source]);
        set_value(ctx, frame.fields[index].data, js_dup(value));
    }
    if (frame.string_ops || frame.nested_reads) {
        rt->jit_stats.string_ops += frame.string_ops;
        rt->jit_stats.nested_reads += frame.nested_reads;
    }
    if (unlikely(code->targets)) {
        uint32_t calls = frame.direct_calls + frame.inlined_calls;
        int flags = code->common_flags;
        rt->jit_stats.block_inlined_calls += flags < 0 ? frame.block_inlined_calls :
            (flags & JIT_BLOCK_CALL) ? calls : 0;
        rt->jit_stats.method_calls += flags < 0 ? frame.method_calls :
            (flags & JIT_METHOD_CALL) ? calls : 0;
        rt->jit_stats.object_calls += flags < 0 ? frame.object_calls :
            (flags & JIT_OBJECT_CALL) ? calls : 0;
        rt->jit_stats.string_inlined_calls += flags < 0 ? frame.string_inlined_calls :
            (flags & JIT_STRING_CALL) ? calls : 0;
        rt->jit_stats.nested_inlined_calls += flags < 0 ? frame.nested_inlined_calls :
            (flags & JIT_NESTED_CALL) ? calls : 0;
        rt->jit_stats.intrinsic_calls += frame.intrinsic_calls;
        rt->jit_stats.elided_allocations += frame.elided_allocations;
        rt->jit_stats.direct_calls += frame.direct_calls;
        rt->jit_stats.inlined_calls += frame.inlined_calls;
        rt->jit_stats.unboxed_args += code->common_arity < 0 ?
            frame.unboxed_args : calls * code->common_arity;
        rt->jit_stats.unboxed_returns += calls;
        rt->jit_stats.calls += calls;
        rt->jit_stats.entries += calls;
        rt->jit_stats.function_entries += calls;
        rt->jit_stats.function_returns += calls;
    }
    rt->jit_stats.iterations += frame.iterations;
    ctx->interrupt_counter = frame.budget;
    if (exit->kind == JIT_HOT_EXIT)
        rt->jit_stats.hot_path_exits++;
    if (!site->function) {
        /* Short cursor walks with no numeric fields can spend most of
           their time crossing into and out of the native loop. Re-sample
           periodically, leaving longer, field-heavy loops unaffected. */
        bool short_walk = code->cursor && !code->field_count &&
                          exit->kind == JIT_LEAVE && frame.iterations <= 7;
        /* For a guarded graph walk that exits at the first header
           test, require another interpreted backedge before reentry. */
        if (code->walk_mask && !frame.iterations && exit->kind == JIT_LEAVE)
            site->cooldown = 1;
        /* A short inner loop may reach OSR only on its final test.
           Calls and cursor walks have separate exit policies. */
        if (!code->cursor && !code->walk_mask && !code->targets &&
            !frame.iterations && exit->kind == JIT_LEAVE) {
            jit_backoff(site, true);
        } else if (!short_walk && (frame.iterations || exit->kind != JIT_HOT_EXIT)) {
            site->early_exits = 0;
        } else if (++site->early_exits >= 4) {
            site->early_exits = 0;
            site->cooldown = short_walk ? 32 : 16;
        }
    }
    bool failed = false;
    if (unlikely(exit->recipe)) {
        site->busy = true;
        sf->cur_pc = b->byte_code_buf + exit->pc;
        frame.materialized = jit_materialize(ctx, sf, code, &frame, exit);
        site->busy = false;
        if (JS_IsException(frame.materialized)) {
            rt->jit_stats.runtime_errors++;
            /* OSR must still restore the locals from the last iteration.
               Its object is confined to the transient operand stack. */
            failed = true;
            frame.materialized = JS_UNDEFINED;
            if (site->function) {
                rt->jit_stats.function_entries++;
                rt->jit_stats.function_exits++;
                if (code->partial) {
                    rt->jit_stats.partial_entries++;
                    rt->jit_stats.partial_exits++;
                }
                return (JITResume){exit->pc, 0, JIT_THROW};
            }
        }
    }
    if (site->function) {
        rt->jit_stats.function_entries++;
        if (unlikely(code->partial)) {
            rt->jit_stats.partial_entries++;
            if (exit->kind == JIT_RETURN)
                rt->jit_stats.partial_returns++;
            else
                rt->jit_stats.partial_exits++;
        }
        if (unlikely(site->returned == UINT16_MAX || site->abandoned == UINT16_MAX)) {
            site->returned >>= 1;
            site->abandoned >>= 1;
        }
        if (likely(exit->kind == JIT_RETURN)) {
            site->returned++;
            site->return_end = max_int(site->return_end, exit->pc);
            site->early_exits = 0;
            rt->jit_stats.function_returns++;
            if (likely(exit->depth)) {
                stack[0] = jit_recover(sf, code, &frame, exit, code->slot_count);
            }
            if (exit->recipe)
                JS_FreeValue(ctx, frame.materialized);
            return (JITResume){-1, exit->depth, JIT_DISPATCH};
        }
        rt->jit_stats.function_exits++;
        /* A preheader that completed native callees or a terminal call
           with a reusable literal layout can pay for the transition.
           Back off from repeatedly forwarding short calls to the VM. */
        bool completed_calls = code->targets && (frame.direct_calls || frame.inlined_calls) &&
                               ((exit->kind == JIT_LEAVE && exit->pc == code->end) ||
                                exit->kind == JIT_INVOKE);
        bool cached_literal = exit->kind == JIT_INVOKE && exit->recipe &&
                              code->recipes[exit->recipe - 1].shape;
        if (exit->kind != JIT_POLL && !completed_calls && !cached_literal)
            site->abandoned++;
        /* Repeatedly failing the same speculation before any useful
           loop work can cost more than interpreting the entire call.
           Keep the code and periodically retry it after a phase change. */
        if (exit->kind == JIT_POLL || completed_calls || cached_literal || frame.iterations ||
            (code->partial && site->returned >= 16 && site->returned >= 3 * site->abandoned)) {
            site->early_exits = 0;
        } else {
            jit_backoff(site, true);
        }
    }
    JSValue previous = JS_UNDEFINED;
    /* A terminal call has no continuation. Only its operands escape.
       Leave the original, owned arguments and locals for VM cleanup. */
    for (i = exit->kind == JIT_INVOKE ? code->slot_count : 0; i < code->slot_count; i++) {
        if (code->walk_mask & (UINT64_C(1) << i))
            continue;
        if (code->cursor == i + 1)
            previous = sf->var_buf[code->slot[i]];
        if (exit->uninitialized & (UINT64_C(1) << i))
            sf->var_buf[code->slot[i]] = JS_UNINITIALIZED;
        else if (frame.iterations && (exit->carried_int & (UINT64_C(1) << i)))
            sf->var_buf[code->slot[i]] = js_int32(frame.slots[i].i32);
        else if (site->mutable_args & (UINT64_C(1) << i))
            sf->arg_buf[code->slot[i] - JIT_ARG] = jit_box(&frame, exit, i);
        else if (code->slot[i] < JIT_ARG && (code->input[i] != JIT_REF || code->cursor == i + 1))
            sf->var_buf[code->slot[i]] = jit_recover(sf, code, &frame, exit, i);
    }
    for (i = 0; i < exit->depth; i++)
        stack[i] = jit_recover(sf, code, &frame, exit, code->slot_count + i);
    /* All recovered references, including operands, now own their roots. */
    JS_FreeValue(ctx, previous);
    if (exit->recipe)
        JS_FreeValue(ctx, frame.materialized);
    if (code->walk_mask)
        jit_restore_walk(ctx, sf, &frame, code, exit);
    if (exit->kind == JIT_OVERFLOW)
        rt->jit_stats.overflows++;
    if (exit->kind == JIT_POLL)
        rt->jit_stats.interrupts++;
    if (exit->kind == JIT_ARRAY_MISS)
        rt->jit_stats.array_exits++;
    if (exit->kind == JIT_TYPED_MISS)
        rt->jit_stats.typed_exits++;
    if (exit->kind == JIT_CALL_MISS)
        rt->jit_stats.call_exits++;
    if (failed)
        return (JITResume){exit->pc, exit->depth, JIT_THROW};
    if (exit->kind == JIT_INVOKE)
        return (JITResume){exit->pc, exit->depth, JIT_TAIL};
    bool skip_edge = exit->kind != JIT_LEAVE && exit->kind != JIT_POLL &&
                     exit->kind != JIT_HOT_EXIT;
    return (JITResume){exit->pc, exit->depth, skip_edge ? JIT_SKIP : JIT_DISPATCH};
miss:
    /* An entry guard miss pays the dispatch cost without executing
       native code. Retry periodically as for early exits. */
    if (site->function)
        jit_backoff(site, false);
    rt->jit_stats.guard_misses++;
    return skip;
}

static void jit_free_sites(JSRuntime *rt, JSFunctionBytecode *b)
{
    JITSite *site = b->jit_loops;
#ifdef CONFIG_BASELINE_JIT
    if (b->jit_baseline) {
        b->jit_baseline->next = site;
        site = b->jit_baseline;
    }
#endif
    if (b->jit_function) {
        b->jit_function->next = site;
        site = b->jit_function;
    }
    while (site) {
        JITSite *next = site->next;
#ifdef ENABLE_DUMPS
        if (check_dump_flag(rt, JS_DUMP_JIT))
            fprintf(stderr, "JIT feedback atom=%u pc=%d calls=%u heat=%u "
                    "int=%08x float=%08x other=%08x\n",
                    b->func_name, site->header, b->jit_calls, site->heat,
                    site->ints, site->floats, site->other);
#endif
        jit_drop_site(rt, site);
        js_free_rt(rt, site);
        site = next;
    }
}

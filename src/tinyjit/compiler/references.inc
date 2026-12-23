/* Only ordinary own data references can be borrowed across a region.
   A native store can overwrite a number, never an object or string. The
   object graph is therefore rooted by the input until the next VM poll. */
static JSValue jit_own_ref(JSObject *obj, JITPath *path)
{
    JSProperty *pr;
    JSShapeProperty *prop;
    if (!obj || (obj->class_id != JS_CLASS_OBJECT && obj->class_id != JS_CLASS_C_FUNCTION) ||
        obj->is_exotic)
        return JS_UNDEFINED;
    JSShape *sh = obj->shape;
    if ((unsigned)path->offset < sh->prop_count) {
        prop = &get_shape_prop(sh)[path->offset];
        if (prop->atom == path->atom && !(prop->flags & JS_PROP_TMASK))
            return obj->prop[path->offset].u.value;
    }
    prop = find_own_property(&pr, obj, path->atom);
    if (!prop || (prop->flags & JS_PROP_TMASK))
        return JS_UNDEFINED;
    path->offset = prop - get_shape_prop(sh);
    return pr->u.value;
}

/* Argument phis are numbered locally. Descendant paths always use their
   final slot in the outer frame, even during leaf analysis. */
static int jit_owner_slot(const JITGraph *g, int slot)
{
    while (g->child && slot < JIT_PATH_BASE) {
        slot = g->ref_slots[slot];
        g = g->parent;
    }
    return slot;
}

static JITGraph *jit_owner_graph(JITGraph *g)
{
    while (g->child)
        g = g->parent;
    return g;
}

static int jit_path_ref(JITGraph *leaf, int receiver, JSAtom atom)
{
    JITGraph *g = jit_owner_graph(leaf);
    int i, slot;
    receiver = jit_owner_slot(leaf, receiver);
    if (receiver >= JIT_METHOD_BASE)
        return 0;
    for (i = 0; i < g->path_count; i++) {
        if (g->paths[i].receiver == receiver && g->paths[i].atom == atom)
            break;
    }
    if (i == JIT_MAX_PATHS)
        return 0;
    slot = JIT_PATH_BASE + i;
    if (i == g->path_count) {
        JITPath *path = &g->paths[i];
        *path = (JITPath){ .atom = atom, .receiver = receiver };
        JSValue value = jit_own_ref(g->objects[receiver], path);
        int boolean = 0;
        if (!g->cursor && !g->walk_mask && JS_IsBool(value)) {
            /* Native stores only replace numbers. A boolean own data
               property cannot change until we return to the VM. */
            boolean = JS_VALUE_GET_BOOL(value) + 1;
        } else if (g->cursor == receiver + 1 && JS_IsNull(value)) {
            /* First observation at the end of a list. The cursor's own
               shape is the candidate, not a guarantee. The entry guard
               will miss on null, and JIT_LINK rechecks every new node. */
            g->objects[slot] = g->objects[receiver];
            g->receivers.classes[slot] = JS_CLASS_OBJECT;
        } else if (JS_VALUE_GET_TAG(value) == JS_TAG_STRING) {
            g->receivers.classes[slot] = JS_CLASS_STRING;
        } else if (JS_IsObject(value)) {
            JSObject *p = JS_VALUE_GET_OBJ(value);
            if (!((p->class_id == JS_CLASS_OBJECT && !p->is_exotic) ||
                  (!leaf->child && p->class_id == JS_CLASS_C_FUNCTION && !p->is_exotic) ||
                  (p->class_id == JS_CLASS_ARRAY && p->fast_array)))
                return 0;
            g->objects[slot] = p;
            g->receivers.classes[slot] = p->class_id;
        } else {
            return 0;
        }
        path->boolean = boolean;
        g->path_count++;
    }
    if (g->paths[i].boolean)
        return jit_value(leaf, JIT_CONST, 0, 0, g->paths[i].boolean - 1, JIT_BOOL, -1);
    if (leaf->child) {
        if (g->receivers.classes[slot] == JS_CLASS_ARRAY)
            return 0;
        leaf->receivers.classes[slot] = g->receivers.classes[slot];
    }
    if (g->walk_mask && g->receivers.classes[slot] != JS_CLASS_OBJECT)
        return 0;
    return jit_value(leaf, JIT_PATH, 0, 0, slot, JIT_REF, -1);
}

static JSValue js_string_charCodeAt(JSContext *ctx, JSValueConst this_val,
                                    int argc, JSValueConst *argv);

static JSValue js_string_slice(JSContext *ctx, JSValueConst this_val,
                               int argc, JSValueConst *argv);

enum { JIT_BUILTIN_CHAR_CODE = 16, JIT_BUILTIN_SLICE };

/* Primitive lookup starts at this realm's String.prototype. Its indexed
   exotic behavior does not affect this named, own data property. */
static JSObject *jit_string_target(JSContext *ctx, JSAtom atom)
{
    JSValue proto = ctx->class_proto[JS_CLASS_STRING];
    JSShapeProperty *prop;
    JSProperty *pr;
    JSObject *fn;
    if (!JS_IsObject(proto) || JS_VALUE_GET_OBJ(proto)->class_id != JS_CLASS_STRING)
        return NULL;
    prop = find_own_property(&pr, JS_VALUE_GET_OBJ(proto), atom);
    if (!prop || (prop->flags & JS_PROP_TMASK) || !JS_IsObject(pr->u.value))
        return NULL;
    fn = JS_VALUE_GET_OBJ(pr->u.value);
    if (fn->class_id != JS_CLASS_C_FUNCTION || fn->u.cfunc.cproto != JS_CFUNC_generic ||
        fn->u.cfunc.c_function.generic != (atom == JS_ATOM_slice ? js_string_slice : js_string_charCodeAt))
        return NULL;
    return fn;
}

/* Relative integer indices use len + index only for negative inputs.
   Both the signed addition and the final endpoint difference fit int32. */
static int jit_slice_index(JITGraph *g, int index, int length)
{
    int sign = jit_value(g, OP_sar, index, jit_const(g, 31), 0, JIT_I32, -1);
    int add = jit_value(g, OP_and, sign, length, 0, JIT_I32, -1);
    int pos = jit_value(g, OP_add, index, add, 0, JIT_I32, -1);
    pos = jit_value(g, JIT_MATH, pos, jit_const(g, 0), JIT_MATH_MAX, JIT_I32, -1);
    return jit_value(g, JIT_MATH, pos, length, JIT_MATH_MIN, JIT_I32, -1);
}

static int jit_slice(JITGraph *g, JITState *state, int pc, int source,
                     const int *args, int argc)
{
    if (g->virtual_parameter || !g->function || argc > 2 ||
        g->recipe_count == JIT_MAX_CALLS)
        return 0;
    for (int i = 0; i < argc; i++)
        if (g->values[args[i]].type != JIT_I32 && g->values[args[i]].type != JIT_UNDEF)
            return 0;
    int poll = jit_snapshot(g, state, pc, JIT_POLL);
    jit_value(g, JIT_HELPER_POLL, 0, 0, 0, JIT_UNDEF, poll);
    int length = jit_value(g, JIT_STRING_LENGTH, 0, 0, source, JIT_I32, -1);
    int start = argc && g->values[args[0]].type == JIT_I32 ?
                jit_slice_index(g, args[0], length) : jit_const(g, 0);
    int end = length;
    if (argc == 2 && g->values[args[1]].type == JIT_I32) {
        end = jit_slice_index(g, args[1], length);
        end = jit_value(g, JIT_MATH, end, start, JIT_MATH_MAX, JIT_I32, -1);
    }
    int i = g->recipe_count++;
    g->slice_count++;
    g->recipes[i] = (JITRecipe){ .source = source + 1 };
    g->initializers[i] = (JITInitializer){ .inputs = {start, end}, .count = 2 };
    return jit_value(g, JIT_CONST, 0, 0, i, JIT_VIRTUAL, -1);
}

/* The property name alone says nothing about a method's implementation.
   Check the actual entry point and its call convention on every entry. */
static double js_math_fabs(double d);
static JSValue js_math_min_max(JSContext *ctx, JSValueConst this_val,
                               int argc, JSValueConst *argv, int magic);

enum { JIT_MATH_NONE, JIT_MATH_ABS, JIT_MATH_MIN, JIT_MATH_MAX };

static int jit_math_kind(JSObject *fn)
{
    if (!fn || fn->class_id != JS_CLASS_C_FUNCTION)
        return JIT_MATH_NONE;
    if (fn->u.cfunc.cproto == JS_CFUNC_f_f &&
        fn->u.cfunc.c_function.f_f == js_math_fabs)
        return JIT_MATH_ABS;
    if (fn->u.cfunc.cproto == JS_CFUNC_generic_magic &&
        fn->u.cfunc.c_function.generic_magic == js_math_min_max)
        return fn->u.cfunc.magic ? JIT_MATH_MAX : JIT_MATH_MIN;
    return JIT_MATH_NONE;
}

static int jit_math_call(JITGraph *g, int kind, const int *args, int argc, int poll)
{
    JITType type = JIT_F64;
    if (kind == JIT_MATH_ABS) {
        /* abs(INT32_MIN) must produce 2147483648. */
        if (argc != 1 || !jit_numeric(g->values[args[0]].type))
            return 0;
    } else if (kind == JIT_MATH_MIN || kind == JIT_MATH_MAX) {
        if (argc != 2 || !jit_numeric(g->values[args[0]].type) ||
            !jit_numeric(g->values[args[1]].type))
            return 0;
        if (g->values[args[0]].type == JIT_I32 && g->values[args[1]].type == JIT_I32)
            type = JIT_I32;
    } else {
        return 0;
    }
    return jit_value(g, JIT_MATH, args[0], argc == 2 ? args[1] : 0, kind, type, poll);
}

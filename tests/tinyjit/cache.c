/* Exercise the public cache and compile budgets in one long-lived runtime. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "quickjs.h"

#define CHECK(expr) do {                                                       \
    if (!(expr)) {                                                             \
        fprintf(stderr, "cache.c:%d: %s\n", __LINE__, #expr);                 \
        goto done;                                                             \
    }                                                                          \
} while (0)

static bool check_arg(JSContext *ctx, JSValueConst fn, JSValue input, int expected)
{
    JSValue v = JS_Call(ctx, fn, JS_UNDEFINED, 1, &input);
    double n;
    bool ok = JS_IsNumber(v) && !JS_ToFloat64(ctx, &n, v) && n == expected;
    JS_FreeValue(ctx, v);
    return ok && !JS_HasException(ctx);
}

static bool check_call(JSContext *ctx, JSValueConst fn, int arg, int expected)
{
    return check_arg(ctx, fn, JS_NewInt32(ctx, arg), expected);
}

static int clear_on_poll(JSContext *ctx, void *opaque)
{
    int *polls = opaque;
    if (++*polls == 2)
        JS_SetJITCacheLimit(JS_GetRuntime(ctx), 0);
    return 0;
}

static bool check_proto(JSContext *ctx, JSValue fn, JSValue expected)
{
    JSValue obj = JS_Call(ctx, fn, JS_UNDEFINED, 0, NULL);
    if (JS_IsException(obj))
        return false;
    JSValue proto = JS_GetPrototype(ctx, obj);
    bool ok = JS_IsStrictEqual(ctx, proto, expected);
    JS_FreeValue(ctx, proto);
    JS_FreeValue(ctx, obj);
    return ok;
}

/* The temporary class prototype can own both the function that holds
   its literal layout and the next site in the eviction list. */
static bool check_shape_cycle(JSContext *ctx, size_t page, bool collect)
{
    JSRuntime *rt = JS_GetRuntime(ctx);
    static const char source[] = "(function(){return {x:1, y:2};})";
    static const char other[] = "(function(n){return n+1;})";
    JSValue fn = JS_Eval(ctx, source, strlen(source), "literal.js", JS_EVAL_TYPE_GLOBAL);
    JSValue next = JS_Eval(ctx, other, strlen(other), "next.js", JS_EVAL_TYPE_GLOBAL);
    JSValue proto = JS_NewObject(ctx);
    JSClassID id = JS_GetClassID(proto);
    JSValue saved = JS_GetClassProto(ctx, id);
    JSJITStats a, b;
    JSMemoryUsage usage;
    bool ok = false;

    JS_SetJITCacheLimit(rt, 0);
    JS_SetJITCacheLimit(rt, 2 * page);
    JS_SetJITThreshold(rt, 1);
    JS_GetJITStats(rt, &a);
    JS_SetClassProto(ctx, id, JS_DupValue(ctx, proto));
    CHECK(check_proto(ctx, fn, proto) && check_proto(ctx, fn, proto));
    JS_ComputeMemoryUsage(rt, &usage);
    JS_SetMemoryLimit(rt, (size_t)usage.malloc_size + 1);
    JSValue failed = JS_Call(ctx, fn, JS_UNDEFINED, 0, NULL);
    JS_SetMemoryLimit(rt, 0);
    bool threw = JS_IsException(failed);
    JS_FreeValue(ctx, failed);
    CHECK(threw);
    JS_FreeValue(ctx, JS_GetException(ctx));
    CHECK(check_proto(ctx, fn, proto));
    JS_SetClassProto(ctx, id, JS_DupValue(ctx, saved));
    CHECK(check_proto(ctx, fn, saved) && check_call(ctx, next, 2, 3));
    CHECK(JS_SetPropertyStr(ctx, proto, "literal", JS_DupValue(ctx, fn)) == 1);
    CHECK(JS_SetPropertyStr(ctx, proto, "next", JS_DupValue(ctx, next)) == 1);
    JS_GetJITStats(rt, &b);
    CHECK(b.objects_created == a.objects_created + 4 && b.runtime_errors == a.runtime_errors + 1);
    ok = true;
done:
    JS_SetClassProto(ctx, id, saved);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, next);
    JS_FreeValue(ctx, proto);
    JS_GetJITStats(rt, &b);
    ok = ok && b.mapped_bytes == 2 * page;
    if (collect)
        JS_RunGC(rt);
    else
        JS_SetJITCacheLimit(rt, 0);
    JS_GetJITStats(rt, &b);
    return ok && !b.mapped_bytes && !b.active_code_bytes;
}

typedef struct {
    int conversions, checks;
    bool deny;
} ConstructorPolicy;

static JSValue constructor_code(JSContext *ctx, JSValueConst obj, void *opaque)
{
    ConstructorPolicy *p = opaque;
    p->conversions++;
    return JS_NewString(ctx, "return base + n");
}

static int constructor_policy(JSContext *ctx, const JSCompileInfo *info, void *opaque)
{
    ConstructorPolicy *p = opaque;
    if (info->type != JS_COMPILE_FUNCTION || info->param_count != 1 ||
        !JS_IsObject(info->body_arg) || !JS_IsString(info->body_string) ||
        !JS_IsString(info->param_strings[0]))
        return -1;
    p->checks++;
    if (!p->deny)
        return 0;
    JS_Throw(ctx, JS_NewInt32(ctx, 73));
    return -1;
}

static bool check_constructor_cache(JSRuntime *rt, size_t page)
{
    static const JSDynamicCodeHooks hooks = {
        .get_code_for_eval = constructor_code,
        .ensure_can_compile = constructor_policy,
    };
    static const char src[] = "Function('n', {})";
    static const char init_a[] = "let base = 10; Function('n', {})";
    static const char init_b[] = "let base = 20; Function('n', {})";
    JSContext *a = NULL, *b = NULL;
    JSValue first = JS_UNDEFINED, next = JS_UNDEFINED, other = JS_UNDEFINED;
    JSMemoryUsage initial, warm, usage;
    ConstructorPolicy policy = { 0 };
    bool ok = false;

    JS_RunGC(rt);
    JS_ComputeMemoryUsage(rt, &initial);
    a = JS_NewContext(rt);
    b = JS_NewContext(rt);
    CHECK(a && b);
    JS_SetJITCacheLimit(rt, 2 * page);
    JS_SetDynamicCodeHooks(rt, &hooks, &policy);
    first = JS_Eval(a, init_a, strlen(init_a), "a.js", JS_EVAL_TYPE_GLOBAL);
    CHECK(JS_IsFunction(a, first) && check_call(a, first, 1, 11));
    JS_RunGC(rt);
    JS_ComputeMemoryUsage(rt, &warm);
    next = JS_Eval(a, src, strlen(src), "a.js", JS_EVAL_TYPE_GLOBAL);
    CHECK(JS_IsFunction(a, next) && !JS_IsStrictEqual(a, first, next));
    CHECK(check_call(a, next, 2, 12));
    JS_RunGC(rt);
    JS_ComputeMemoryUsage(rt, &usage);
    /* Both functions are live, but the second must reuse the bytecode. */
    CHECK(usage.js_func_count == warm.js_func_count);

    /* Rechecking the host policy is mandatory even on an exact hit. */
    policy.deny = true;
    other = JS_Eval(a, src, strlen(src), "a.js", JS_EVAL_TYPE_GLOBAL);
    CHECK(JS_IsException(other));
    other = JS_GetException(a);
    CHECK(JS_VALUE_GET_TAG(other) == JS_TAG_INT && JS_VALUE_GET_INT(other) == 73);
    JS_FreeValue(a, other);
    policy.deny = false;
    other = JS_Eval(b, init_b, strlen(init_b), "b.js", JS_EVAL_TYPE_GLOBAL);
    CHECK(JS_IsFunction(b, other) && check_call(b, other, 3, 23));
    CHECK(policy.conversions == 4 && policy.checks == 4);

    /* A retained function keeps its own realm alive, not the caller's. */
    JS_FreeContext(a);
    a = NULL;
    JS_RunGC(rt);
    CHECK(check_call(b, first, 4, 14) && check_call(b, other, 5, 25));
    ok = true;
done:
    JS_SetDynamicCodeHooks(rt, NULL, NULL);
    JS_FreeValueRT(rt, first);
    JS_FreeValueRT(rt, next);
    JS_FreeValueRT(rt, other);
    if (a)
        JS_FreeContext(a);
    if (b)
        JS_FreeContext(b);
    JS_RunGC(rt);
    JS_ComputeMemoryUsage(rt, &usage);
    return ok && usage.js_func_count == initial.js_func_count;
}

int main(void)
{
    enum { ADD1, ADD2, ADD3, ADD4, RAISE, TRIPLE, SUM, APPLY, LARGE, INLINE_APPLY, N };
    static const char *const sources[N] = {
        "(function(n){return n+1;})", "(function(n){return n+2;})",
        "(function(n){return n+3;})", "(function(n){return n+4;})",
        "(function(n){throw 37;})", "(function(n){return n*3;})",
        "(function(n){var s=0;for(var i=0;i<n;i++)s+=i;return s;})",
        "(function(f){return f(2);})",
        "(function(x){return x+x+x+x+x+x+x+x+x+x+x+x;})",
        "(function(f){return f(2)+1;})",
    };
    JSRuntime *rt = JS_NewRuntime();
    JSContext *ctx = rt ? JS_NewContext(rt) : NULL;
    JSValue fn[N], value;
    JSJITStats a, b;
    JSMemoryUsage used, flushed;
    void *scratch = NULL;
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    int polls = 0, created = 0;
    bool ok = false;
    CHECK(ctx && JS_SetJITMode(rt, JS_JIT_OFF));
    while (created < N) {
        const char *src = sources[created];
        value = JS_Eval(ctx, src, strlen(src), "cache.js", JS_EVAL_TYPE_GLOBAL);
        fn[created++] = value;
        CHECK(JS_IsFunction(ctx, value));
        /* Make bytecode reclamation depend on cycle collection. */
        CHECK(JS_SetPropertyStr(ctx, value, "self", JS_DupValue(ctx, value)) == 1);
    }
    JS_SetJITThreshold(rt, 1);
    JS_SetJITCacheLimit(rt, 2 * page);
    CHECK(JS_SetJITMode(rt, JS_JIT_ON));

    /* A hit on the first function protects it from the next eviction. */
    CHECK(check_call(ctx, fn[ADD1], 1, 2) && check_call(ctx, fn[ADD2], 1, 3));
    CHECK(check_call(ctx, fn[ADD1], 2, 3) && check_call(ctx, fn[ADD3], 1, 4));
    JS_GetJITStats(rt, &a);
    CHECK(a.compile_attempts == 3 && a.compiled == 3 && a.cache_evictions == 1);
    CHECK(a.mapped_bytes == 2 * page && a.peak_mapped_bytes == 2 * page);
    JS_SetJITCompileBudget(rt, 0);
    for (int i = 0; i < 8; i++) {
        CHECK(JS_SetJITMode(rt, JS_JIT_OFF) && check_call(ctx, fn[ADD1], i, i + 1));
        CHECK(JS_SetJITMode(rt, JS_JIT_PROFILE) && check_call(ctx, fn[ADD1], i, i + 1));
        CHECK(JS_SetJITMode(rt, JS_JIT_ON) && check_call(ctx, fn[ADD1], i, i + 1));
        CHECK(check_call(ctx, fn[ADD2], i, i + 2));
    }
    CHECK(check_call(ctx, fn[ADD4], 10, 14));
    JS_GetJITStats(rt, &b);
    CHECK(b.entries == a.entries + 8 && b.compile_attempts == a.compile_attempts);
    CHECK(b.budget_skips > a.budget_skips);

    /* Both code pages and their metadata must be released and uncharged. */
    JS_ComputeMemoryUsage(rt, &used);
    JS_SetMemoryLimit(rt, (size_t)used.malloc_size + 1);
    scratch = js_malloc_rt(rt, page);
    CHECK(!scratch);
    JS_SetJITCacheLimit(rt, 0);
    JS_ComputeMemoryUsage(rt, &flushed);
    CHECK(used.malloc_size - flushed.malloc_size >= (int64_t)b.mapped_bytes);
    scratch = js_malloc_rt(rt, page);
    CHECK(scratch);
    js_free_rt(rt, scratch);
    scratch = NULL;
    JS_SetMemoryLimit(rt, 0);
    JS_SetJITCompileBudget(rt, 1);
    for (int i = 0; i < 64; i++)
        CHECK(check_call(ctx, fn[ADD1], i, i + 1));
    JS_GetJITStats(rt, &a);
    CHECK(!a.mapped_bytes && !a.active_code_bytes && a.compile_attempts == b.compile_attempts);

    /* An unsupported throwing body consumes the finite attempt but must
       preserve its original exception. No second compilation is allowed. */
    JS_SetJITCacheLimit(rt, 2 * page);
    value = JS_Call(ctx, fn[RAISE], JS_UNDEFINED, 0, NULL);
    CHECK(JS_IsException(value));
    value = JS_GetException(ctx);
    bool correct = JS_VALUE_GET_TAG(value) == JS_TAG_INT && JS_VALUE_GET_INT(value) == 37;
    JS_FreeValue(ctx, value);
    CHECK(correct && check_call(ctx, fn[TRIPLE], 7, 21));
    JS_GetJITStats(rt, &b);
    CHECK(b.compile_attempts == a.compile_attempts + 1 && !b.mapped_bytes);

    /* A tight limit leaves room for a call, but not the scratch graph.
       A failed optimization must still return the interpreted result. */
    JS_SetJITCompileBudget(rt, UINT32_MAX);
    JS_ComputeMemoryUsage(rt, &used);
    JS_SetMemoryLimit(rt, (size_t)used.malloc_size + 8192);
    for (int i = 0; i < 64; i++)
        CHECK(check_call(ctx, fn[TRIPLE], i, i * 3));
    JS_GetJITStats(rt, &a);
    CHECK(!a.mapped_bytes && a.compile_attempts > b.compile_attempts);
    JS_SetMemoryLimit(rt, 0);
    for (int i = 0; i < 64; i++)
        CHECK(check_call(ctx, fn[TRIPLE], i, i * 3));
    JS_GetJITStats(rt, &b);
    CHECK(b.mapped_bytes == page && b.function_returns > a.function_returns);
    JS_SetJITCacheLimit(rt, 0);

    /* A larger allowance can build a caller but run out of memory on
       its nested graph. Once unrestricted, the same site must inline. */
    JS_SetJITCacheLimit(rt, 2 * page);
    JS_SetJITCompileBudget(rt, 1);
    JS_ComputeMemoryUsage(rt, &used);
    JS_SetMemoryLimit(rt, (size_t)used.malloc_size + 192 * 1024);
    CHECK(check_arg(ctx, fn[INLINE_APPLY], fn[ADD1], 4));
    JS_SetMemoryLimit(rt, 0);
    JS_SetJITCompileBudget(rt, UINT32_MAX);
    for (int i = 0; i < 64; i++)
        CHECK(check_arg(ctx, fn[INLINE_APPLY], fn[ADD1], 4));
    JS_GetJITStats(rt, &a);
    CHECK(a.inlined_calls > b.inlined_calls);
    JS_SetJITCacheLimit(rt, 0);

    /* A direct call needs two mappings. If only the child fits, discard it
       with its failed parent instead of leaking a partial cache entry. */
    JS_SetJITCompileBudget(rt, 1);
    JS_SetJITCacheLimit(rt, page);
    JS_GetJITStats(rt, &a);
    CHECK(check_arg(ctx, fn[APPLY], fn[LARGE], 24));
    JS_GetJITStats(rt, &b);
    CHECK(!b.mapped_bytes && !b.active_code_bytes);
    CHECK(b.compile_attempts == a.compile_attempts + 1 && b.budget_skips > a.budget_skips);
    JS_SetJITCacheLimit(rt, 2 * page);
    JS_SetJITCompileBudget(rt, UINT32_MAX);
    for (int i = 0; i < 64; i++)
        CHECK(check_arg(ctx, fn[APPLY], fn[LARGE], 24));
    JS_GetJITStats(rt, &a);
    CHECK(a.direct_calls && a.mapped_bytes == 2 * page);

    /* Flush on an interrupt after OSR. Continue in the interpreter. */
    JS_SetJITThreshold(rt, 4);
    JS_SetInterruptHandler(rt, clear_on_poll, &polls);
    CHECK(check_call(ctx, fn[SUM], 60000, 1799970000));
    JS_SetInterruptHandler(rt, NULL, NULL);
    JS_GetJITStats(rt, &b);
    CHECK(polls > 2 && b.iterations && b.interrupts && !b.mapped_bytes);
    CHECK(!b.active_code_bytes && b.cache_evictions > a.cache_evictions);

    /* Keep the same bytecode live through many rounds of eviction. */
    JS_SetJITCacheLimit(rt, 2 * page);
    for (int i = 0; i < 1024; i++) {
        int j = i % 4;
        CHECK(check_call(ctx, fn[j], i, i + j + 1));
    }
    JS_GetJITStats(rt, &a);
    CHECK(a.cache_evictions > b.cache_evictions + 10 && a.active_code_bytes);
    CHECK(a.mapped_bytes && a.peak_mapped_bytes == 2 * page);
    CHECK(check_shape_cycle(ctx, page, false));
    CHECK(check_shape_cycle(ctx, page, true));
    CHECK(check_constructor_cache(rt, page));
    ok = true;
done:
    if (ctx) {
        JS_SetInterruptHandler(rt, NULL, NULL);
        JS_SetMemoryLimit(rt, 0);
        js_free_rt(rt, scratch);
        while (created)
            JS_FreeValue(ctx, fn[--created]);
        JS_RunGC(rt);
        JS_GetJITStats(rt, &b);
        if (b.mapped_bytes || b.active_code_bytes) {
            fprintf(stderr, "JIT mappings survived cycle collection\n");
            ok = false;
        }
        JS_FreeContext(ctx);
    }
    if (rt)
        JS_FreeRuntime(rt);
    return !ok;
}

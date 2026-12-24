/* Run a loop with TinyJIT and read the runtime counters. */
#include <inttypes.h>
#include <stdio.h>
#include "quickjs.h"

int main(void)
{
    static const char script[] =
        "function sum(n) { let s = 0; for (let i = 0; i < n; i++) s += i; return s; }"
        "sum(10000)";
    JSRuntime *rt = JS_NewRuntime();
    if (!rt)
        return 1;
    if (!JS_SetJITMode(rt, JS_JIT_ON)) {
        fprintf(stderr, "TinyJIT is unavailable in this build\n");
        JS_FreeRuntime(rt);
        return 1;
    }
    JS_SetJITCacheLimit(rt, 4 * 1024 * 1024);
    JSContext *ctx = JS_NewContext(rt);
    if (!ctx) {
        JS_FreeRuntime(rt);
        return 1;
    }

    JSValue value = JS_Eval(ctx, script, sizeof(script) - 1, "sum.js", JS_EVAL_TYPE_GLOBAL);
    int32_t result;
    int status = 1;
    if (JS_IsException(value) || JS_ToInt32(ctx, &result, value) < 0) {
        JSValue exception = JS_GetException(ctx);
        const char *message = JS_ToCString(ctx, exception);
        fprintf(stderr, "%s\n", message ? message : "JavaScript exception");
        JS_FreeCString(ctx, message);
        JS_FreeValue(ctx, exception);
    } else {
        JSJITStats stats;
        JS_GetJITStats(rt, &stats);
        printf("sum=%" PRId32 " iterations=%" PRIu64 "\n", result, stats.iterations);
        status = 0;
    }
    JS_FreeValue(ctx, value);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return status;
}

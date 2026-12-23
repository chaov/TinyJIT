/* Differential host reentry, cancellation, cache pressure and recovery.
   Link the same source with the upstream library using -DSTOCK. */
#include <stdio.h>
#include <string.h>
#include "quickjs.h"

static int scenario, hits, polls, last, nested;

static JSValue evaluate(JSContext *ctx, const char *source)
{
    return JS_Eval(ctx, source, strlen(source), "callback.js", JS_EVAL_TYPE_GLOBAL);
}

static int interrupt(JSContext *ctx, void *opaque)
{
    return ++polls == 4 && scenario == 3;
}

static JSValue host(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv)
{
    JSRuntime *rt = JS_GetRuntime(ctx);
    int i;
    if (argc != 1 || JS_ToInt32(ctx, &i, argv[0]))
        return JS_EXCEPTION;
    hits++;
    last = i;
    if (i == 353) {
        JS_RunGC(rt);
        JSValue v = evaluate(ctx, "run(91)");
        if (JS_IsException(v))
            return v;
        if (JS_ToInt32(ctx, &nested, v)) {
            JS_FreeValue(ctx, v);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, v);
    }
    if (i == 1200) {
        if (scenario == 1)
            return JS_ThrowRangeError(ctx, "host");
#ifndef STOCK
        if (scenario == 2)
            JS_SetJITCacheLimit(rt, 0);
        if (scenario == 4)
            JS_SetJITMode(rt, JS_JIT_OFF);
#endif
    }
    return JS_NewInt32(ctx, i & 127);
}

static int check(int enabled)
{
    hits = polls = nested = last = 0;
    JSRuntime *rt = JS_NewRuntime();
    JSContext *ctx = JS_NewContext(rt);
#ifndef STOCK
    JS_SetJITThreshold(rt, 4);
    JS_SetJITMode(rt, enabled ? JS_JIT_ON : JS_JIT_OFF);
#endif
    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, global, "hook", JS_NewCFunction(ctx, host, "hook", 1));
    JS_FreeValue(ctx, global);
    JS_SetInterruptHandler(rt, interrupt, NULL);
#ifdef BASELINE_HOST
    JSValue val = evaluate(ctx, "const holder={hook};"
                                "function call(o,i){const f=o.hook;return f(i)}"
                                "function run(n){let s=0;for(let i=0;i<n;i++)s+=call(holder,i);return s}"
                                "run(45000)");
#else
    JSValue val = evaluate(ctx, "function run(n){let s=0;for(let i=0;i<n;i++)s+=hook(i);return s}"
                                "run(45000)");
#endif
    JS_SetInterruptHandler(rt, NULL, NULL);
    int threw = JS_IsException(val);
    if (threw)
        val = JS_GetException(ctx);
    const char *text = JS_ToCString(ctx, val);
    printf("%d %d %d %d %d %d %s\n", scenario, hits, polls, last, nested, threw, text);
    JS_FreeCString(ctx, text);
    JS_FreeValue(ctx, val);
    if (threw != (scenario == 1 || scenario == 3) || nested != 4095)
        return 1;
#ifndef STOCK
    JSJITStats s;
    JS_GetJITStats(rt, &s);
#ifdef BASELINE_HOST
    if (enabled && (s.baseline_entries < 1000 || (scenario == 2 && s.mapped_bytes)))
        return 2;
#else
    if (enabled && (s.runtime_calls < 1000 || (scenario == 2 && s.mapped_bytes) ||
                    (scenario == 1 && !s.runtime_errors)))
        return 2;
#endif
    JS_SetJITCacheLimit(rt, 1 << 20);
    JS_SetJITMode(rt, enabled ? JS_JIT_ON : JS_JIT_OFF);
#endif
    JS_RunGC(rt);
    val = evaluate(ctx, "run(1000)");
    int n;
    if (JS_IsException(val) || JS_ToInt32(ctx, &n, val))
        return 3;
    printf("recovery %d %d\n", n, hits);
    JS_FreeValue(ctx, val);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return 0;
}

int main(int argc, char **argv)
{
    for (scenario = 0; scenario < 5; scenario++) {
        int status = check(argc > 1 && !strcmp(argv[1], "on"));
        if (status)
            return status;
    }
    return 0;
}

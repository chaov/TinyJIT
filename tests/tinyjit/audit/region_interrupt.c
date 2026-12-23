/* Compare this program's stdout with the upstream interpreter. Move the
   interrupt across JS entry, slice lookup/call and the loop backedge.
   The index observed by the replacement detects a duplicated or lost poll. */
#include <stdio.h>
#include <string.h>
#include "quickjs.h"

typedef struct {
    JSValue proto, replacement;
    int polls, change, stop, failed;
} Probe;

static JSValue run(JSContext *ctx, const char *source)
{
    return JS_Eval(ctx, source, strlen(source), "region.js", JS_EVAL_TYPE_GLOBAL);
}

static int handle(JSContext *ctx, void *opaque)
{
    Probe *p = opaque;
    if (++p->polls == p->change) {
        /* Plain, writable data slot on a fresh realm's String.prototype. */
        if (JS_SetPropertyStr(ctx, p->proto, "slice",
                              JS_DupValue(ctx, p->replacement)) != 1)
            p->failed = 1;
    }
    return p->failed || p->polls == p->stop;
}

static int check(int phase, int stop, int enabled)
{
    JSRuntime *rt = JS_NewRuntime();
    if (!rt)
        return 0;
    JSContext *ctx = JS_NewContext(rt);
    if (!ctx) {
        JS_FreeRuntime(rt);
        return 0;
    }
#ifndef STOCK
    JSJITStats before, after;
    JS_SetJITMode(rt, enabled ? JS_JIT_ON : JS_JIT_OFF);
    JS_SetJITThreshold(rt, 4);
#endif
    Probe p = { .change = stop ? 0 : 3, .stop = stop };
    p.proto = run(ctx, "String.prototype");
    p.replacement = run(ctx,
        "let first=-1, hits=0;"
        "function span(s,i){const part=s.slice(i,i+2);return part.length;}"
        "function loop(fn,s,n){let sum=0;for(let i=0;i<n;i++)sum+=fn(s,i);return sum;}"
        "function noop(){}"
        "function replace(i){if(!hits++)first=i;return 'abc';}"
        "const input='abcdef'; loop(span,input,16384);replace");
    for (int i = 0; i < phase; ++i)
        JS_FreeValue(ctx, run(ctx, "noop()"));
    int ok = JS_IsObject(p.proto) && JS_IsFunction(ctx, p.replacement);
#ifndef STOCK
    JS_GetJITStats(rt, &before);
#endif
    JS_SetInterruptHandler(rt, handle, &p);
    JSValue result = run(ctx, "loop(span,input,32768)");
    JS_SetInterruptHandler(rt, NULL, NULL);
    int32_t sum = -1;
    if (stop) {
        JSValue exc = JS_GetException(ctx);
        ok &= JS_IsException(result) && JS_IsUncatchableError(exc) && p.polls == stop;
        JS_FreeValue(ctx, exc);
    } else {
        ok &= JS_IsNumber(result) && !JS_ToInt32(ctx, &sum, result) && p.polls >= 3;
    }
    JS_FreeValue(ctx, result);
#ifndef STOCK
    JS_GetJITStats(rt, &after);
    if (enabled) {
        ok &= after.interrupts > before.interrupts &&
              after.inlined_calls > before.inlined_calls &&
              (stop || after.method_misses > before.method_misses);
    }
#endif
    JS_RunGC(rt);
    JSValue observed = run(ctx, "JSON.stringify([first,hits,loop(span,input,10)])");
    const char *text = JS_ToCString(ctx, observed);
    ok &= text && !p.failed && !JS_HasException(ctx);
    printf("%d %d %d %d %s %s\n", phase, stop, p.polls, sum,
           text ? text : "error", ok ? "PASS" : "FAIL");
    JS_FreeCString(ctx, text);
    JS_FreeValue(ctx, observed);
    JS_FreeValue(ctx, p.replacement);
    JS_FreeValue(ctx, p.proto);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return ok;
}

int main(int argc, char **argv)
{
    int ok = 1, enabled = argc == 2 && !strcmp(argv[1], "on");
    for (int phase = 0; phase < 4; ++phase) {
        ok &= check(phase, 0, enabled);
        ok &= check(phase, 3, enabled);
    }
    return !ok;
}

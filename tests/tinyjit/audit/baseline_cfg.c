/* A complete Baseline function with three destinations and a Runtime read on
   each path. Count entries after warming with the same actual call ABI. */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "quickjs.h"

static const char source[] =
    "(function choose(text,n){"
    " if(n<0)return text[1];"
    " if(n===0)return text[0];"
    " return text[2];"
    "})";

static int iteration(JSContext *ctx, JSValueConst fn, JSValueConst str, int n)
{
    JSValue args[] = {JS_DupValue(ctx, str), JS_NewInt32(ctx, n)};
    JSValue value = JS_Call(ctx, fn, JS_UNDEFINED, 2, args);
    const char *text = JS_ToCString(ctx, value);
    int expected = n < 0 ? 'B' : n == 0 ? 'A' : 'C';
    int ok = text && text[0] == expected && text[1] == 0;
    if (text)
        JS_FreeCString(ctx, text);
    JS_FreeValue(ctx, value);
    JS_FreeValue(ctx, args[0]);
    return ok;
}

int main(int argc, char **argv)
{
    JSRuntime *rt = JS_NewRuntime();
    if (!rt)
        return 1;
    JSContext *ctx = JS_NewContext(rt);
    if (!ctx) {
        JS_FreeRuntime(rt);
        return 1;
    }
#ifndef STOCK
    bool enabled = argc > 1 && !strcmp(argv[1], "on");
    JS_SetJITMode(rt, enabled ? JS_JIT_ON : JS_JIT_OFF);
    JS_SetJITThreshold(rt, 4);
#endif
    JSValue fn = JS_Eval(ctx, source, sizeof(source) - 1, "cfg.js", JS_EVAL_TYPE_GLOBAL);
    JSValue text = JS_NewString(ctx, "ABC");
    int ok = !JS_IsException(fn) && !JS_IsException(text);
    for (int i = 0; ok && i < 50; i++)
        ok = iteration(ctx, fn, text, i % 3 - 1);
#ifndef STOCK
    JSJITStats before, after;
    JS_GetJITStats(rt, &before);
#endif
    for (int i = 0; ok && i < 3000; i++)
        ok = iteration(ctx, fn, text, i % 3 - 1);
#ifndef STOCK
    JS_GetJITStats(rt, &after);
    uint64_t entries = after.baseline_entries - before.baseline_entries;
    fprintf(stderr, "Baseline entries: %" PRIu64 "\n", entries);
    ok = ok && entries == (enabled ? 3000 : 0);
#endif
    if (ok)
        puts("3000 post-warmup calls returned the expected strings");
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, text);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return ok ? 0 : 1;
}

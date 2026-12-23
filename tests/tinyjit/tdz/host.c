/* Drop the last array root during a real OSR poll. The cursor must already
   own the old object and release it at the next lexical declaration. */
#include <stdio.h>
#include <string.h>
#include "quickjs.h"

typedef struct {
    JSValue array, next;
    int polls, finalized, action;
    bool failed;
    uint64_t iterations, misses, at_release;
} State;

static void finalize(JSRuntime *rt, JSValueConst obj)
{
    State *s = JS_GetRuntimeOpaque(rt);
    JSJITStats stats;
    JS_GetJITStats(rt, &stats);
    s->at_release = stats.guard_misses;
    s->finalized++;
}

static int poll(JSContext *ctx, void *opaque)
{
    State *s = opaque;
    JSRuntime *rt = JS_GetRuntime(ctx);
    JSJITStats stats;
    if (++s->polls != 2)
        return 0;
    JS_GetJITStats(rt, &stats);
    s->iterations = stats.iterations;
    s->misses = stats.guard_misses;
    if (JS_SetPropertyUint32(ctx, s->array, 0, JS_DupValue(ctx, s->next)) != 1 || s->finalized)
        s->failed = true;
    if (s->action == 2)
        JS_SetJITCacheLimit(rt, 0);
    return s->action == 1;
}

static bool check(bool native, int action, int *expected)
{
    State s = { .action = action };
    JSRuntime *rt = JS_NewRuntime();
    if (!rt)
        return false;
    JS_SetRuntimeOpaque(rt, &s);
    JSContext *ctx = JS_NewContext(rt);
    if (!ctx) {
        JS_FreeRuntime(rt);
        return false;
    }
    JS_SetJITMode(rt, native ? JS_JIT_ON : JS_JIT_OFF);
    JS_SetJITThreshold(rt, 8);
    JSClassID id = 0;
    JS_NewClassID(rt, &id);
    JSClassDef def = { .class_name = "Witness", .finalizer = finalize };
    JSValue global = JS_GetGlobalObject(ctx);
    s.array = JS_NewArray(ctx);
    s.next = JS_NewObject(ctx);
    JSValue first = JS_NewObject(ctx);
    bool ok = JS_NewClass(rt, id, &def) == 0 &&
        JS_SetPropertyStr(ctx, first, "v", JS_NewInt32(ctx, 1)) == 1 &&
        JS_SetPropertyStr(ctx, first, "w", JS_NewObjectClass(ctx, id)) == 1 &&
        JS_SetPropertyStr(ctx, s.next, "v", JS_NewInt32(ctx, 2)) == 1 &&
        JS_SetPropertyUint32(ctx, s.array, 0, JS_DupValue(ctx, first)) == 1 &&
        JS_SetPropertyStr(ctx, global, "data", JS_DupValue(ctx, s.array)) == 1;
    JS_FreeValue(ctx, first);
    /* The sole poll must be on the latch: a poll at a forward test
       would resume in the VM before rechecking the OSR guards. */
    const char *src = "function f(a,n){let sum=0,i=0; do {"
                      "const item=a[0]; sum+=item.v; i++;}while(i<n);return sum;} f(data,50000)";
    JS_SetInterruptHandler(rt, poll, &s);
    JSValue result = JS_Eval(ctx, src, strlen(src), "tdz.js", JS_EVAL_TYPE_GLOBAL);
    JS_SetInterruptHandler(rt, NULL, NULL);
    JSJITStats stats;
    JS_GetJITStats(rt, &stats);
    int value = 0;
    if (action == 1) {
        JSValue ex = JS_GetException(ctx);
        ok = ok && JS_IsException(result) && JS_IsUncatchableError(ex);
        JS_FreeValue(ctx, ex);
    } else {
        ok = ok && JS_IsNumber(result) && !JS_ToInt32(ctx, &value, result) && value > 50000 && value < 100000;
        if (!native)
            *expected = value;
        ok = ok && *expected == value;
    }
    JS_FreeValue(ctx, result);
    ok = ok && !s.failed && s.finalized == 1 && !JS_HasException(ctx);
    if (native)
        ok = ok && s.iterations > 0 && stats.interrupts > 0 && !stats.compile_failures &&
            (action != 0 || s.at_release > s.misses) && (action != 2 || stats.cache_evictions);
    else
        ok = ok && !stats.entries;
    JS_RunGC(rt);
    JSValue again = JS_Eval(ctx, "f(data,4)", 9, "resume.js", JS_EVAL_TYPE_GLOBAL);
    int n;
    ok = ok && JS_IsNumber(again) && !JS_ToInt32(ctx, &n, again) && n == 8;
    JS_FreeValue(ctx, again);
    JS_FreeValue(ctx, global);
    JS_FreeValue(ctx, s.array);
    JS_FreeValue(ctx, s.next);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    ok = ok && s.finalized == 1;
    printf("on=%d action=%d result=%d polls=%d native_before_change=%llu misses=%llu->%llu finalized=%d %s\n",
           native, action, value, s.polls, (unsigned long long)s.iterations,
           (unsigned long long)s.misses, (unsigned long long)s.at_release, s.finalized, ok ? "PASS" : "FAIL");
    return ok;
}

int main(void)
{
    bool ok = true;
    for (int action = 0; action < 3; action++) {
        int expected = 0;
        ok &= check(false, action, &expected);
        ok &= check(true, action, &expected);
    }
    return !ok;
}

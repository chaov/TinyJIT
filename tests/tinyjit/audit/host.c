/* Host-controlled object truthiness survives property probes and SSA joins.
   Compile against a JIT-enabled library, or use -DINTERPRETER_ONLY for stock. */
#include <stdio.h>
#include <string.h>
#include "quickjs.h"

static int check_truth(int native, int proxy, const char *probe)
{
    char warm[1024];
    int n = snprintf(warm, sizeof(warm),
        "function f(a,k,h){if(%s){if(h ? a : 0)return 123;return 100;}return -1;}"
        "function g(a,k,h){if(%s){if(h ? a : false)return 123;return 100;}return -1;}"
        "function v(a,k,h){if(%s){if(h ? a : undefined)return 123;return 100;}return -1;}"
        "function r(){return [f(o,'a',1),g(o,'a',1),v(o,'a',1)].join(',');}"
        "for(let i=0;i<40;++i)r();r()", probe, probe, probe);
    if (n < 0 || (size_t)n >= sizeof(warm))
        return 0;
    const char *expected[] = {"123,123,123", "100,100,100"};
    JSRuntime *rt = JS_NewRuntime();
    if (!rt)
        return 0;
    JSContext *ctx = JS_NewContext(rt);
    if (!ctx) {
        JS_FreeRuntime(rt);
        return 0;
    }
#ifndef INTERPRETER_ONLY
    JS_SetJITThreshold(rt, 2);
    JS_SetJITMode(rt, native ? JS_JIT_ON : JS_JIT_OFF);
#endif
    JSValue global = JS_GetGlobalObject(ctx), obj = JS_NewObject(ctx);
    int ok = !JS_IsException(obj) &&
        JS_SetPropertyStr(ctx, obj, "a", JS_NewInt32(ctx, 1)) == 1 &&
        JS_SetPropertyStr(ctx, global, "o", JS_DupValue(ctx, obj)) == 1;
    for (int i = 0; i < 2 && ok; i++) {
        const char *src = i == 0 ? warm : "r()";
        if (i && proxy) {
            const char *p = "o=new Proxy(o,{})";
            JSValue wrapper = JS_Eval(ctx, p, strlen(p), "proxy.js", JS_EVAL_TYPE_GLOBAL);
            if (JS_IsException(wrapper)) {
                ok = 0;
                break;
            }
            JS_SetIsHTMLDDA(ctx, wrapper);
            JS_FreeValue(ctx, wrapper);
        } else if (i) {
            JS_SetIsHTMLDDA(ctx, obj);
        }
        JSValue out = JS_Eval(ctx, src, strlen(src), "truth.js", JS_EVAL_TYPE_GLOBAL);
        const char *str = JS_IsException(out) ? NULL : JS_ToCString(ctx, out);
        ok = str && !strcmp(str, expected[i]);
        printf("native=%d marked=%d result=%s expected=%s", native, i,
               str ? str : "exception", expected[i]);
#ifndef INTERPRETER_ONLY
        JSJITStats stats;
        JS_GetJITStats(rt, &stats);
        printf(" native_returns=%llu guard_misses=%llu",
               (unsigned long long)stats.function_returns,
               (unsigned long long)stats.guard_misses);
        if (native && !i)
            ok = ok && stats.function_returns >= 100;
#endif
        puts(ok ? " PASS" : " FAIL");
        if (str)
            JS_FreeCString(ctx, str);
        JS_FreeValue(ctx, out);
    }
    JS_FreeValue(ctx, obj);
    JS_FreeValue(ctx, global);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return ok;
}

int main(void)
{
    const char *ops[] = {
        "k in a",
        "Object.hasOwn(a,k)",
        "Object.prototype.hasOwnProperty.call(a,k)"
    };
    int ok = 1;
    for (int proxy = 0; proxy < 2; proxy++) {
        for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
            printf("probe=%s proxy=%d\n", ops[i], proxy);
            ok &= check_truth(0, proxy, ops[i]);
#ifndef INTERPRETER_ONLY
            ok &= check_truth(1, proxy, ops[i]);
#endif
        }
    }
    return !ok;
}

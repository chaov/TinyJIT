/* Exercise real VM interrupts in both modes, reusing the same context. */
#include <stdio.h>
#include <string.h>
#include "quickjs.h"

typedef struct {
    int calls;
    int stop_at;
    JSValueConst array;
    uint8_t *typed_element;
    uint64_t polls_at_change;
} Counter;

static int on_interrupt(JSContext *ctx, void *opaque)
{
    Counter *counter = opaque;
    counter->calls++;
    if (counter->calls == 2 &&
        (JS_IsObject(counter->array) || counter->typed_element)) {
        JSJITStats stats;
        JS_GetJITStats(JS_GetRuntime(ctx), &stats);
        counter->polls_at_change = stats.interrupts;
        if (counter->typed_element) {
            const double value = 17.5;
            memcpy(counter->typed_element, &value, sizeof(value));
        } else {
            /* Replacing an existing dense number neither allocates
               nor invokes JS on this plain array. */
            if (JS_SetPropertyUint32(ctx, counter->array, 50000,
                                     JS_NewFloat64(ctx, 17.5)) != 1)
                return 1;
        }
    }
    return counter->calls == counter->stop_at;
}

static int check_loop(JSContext *ctx, JSJITMode mode, const char *source,
                      int expected_calls, double expected_result, int stop_at,
                      JSValueConst array, uint8_t *typed_element)
{
    JSRuntime *rt = JS_GetRuntime(ctx);
    JSJITStats before, after;
    Counter counter = {0, stop_at, array, typed_element, 0};
    int ok;

    JS_GetJITStats(rt, &before);
    JS_SetInterruptHandler(rt, on_interrupt, &counter);
    JSValue result = JS_Eval(ctx, source, strlen(source), "interrupt.js",
                             JS_EVAL_TYPE_GLOBAL);
    JS_SetInterruptHandler(rt, NULL, NULL);
    JS_GetJITStats(rt, &after);

    if (stop_at) {
        int threw = JS_IsException(result) && JS_HasException(ctx);
        JSValue exc = threw ? JS_GetException(ctx) : JS_UNDEFINED;
        ok = threw && JS_IsUncatchableError(exc);
        JS_FreeValue(ctx, exc);
    } else {
        double n;
        ok = JS_IsNumber(result) && JS_ToFloat64(ctx, &n, result) == 0 &&
             n == expected_result;
    }
    JS_FreeValue(ctx, result);
    ok = ok && !JS_HasException(ctx) && counter.calls == expected_calls;
    if (mode == JS_JIT_ON) {
        ok = ok && after.entries > before.entries &&
             after.iterations > before.iterations &&
             after.interrupts > before.interrupts;
        if (JS_IsObject(array) || typed_element)
            ok = ok && counter.polls_at_change > before.interrupts &&
                 after.interrupts > counter.polls_at_change;
    } else {
        ok = ok && after.entries == before.entries;
    }
    printf("jit=%s %s calls=%d %s\n",
           mode == JS_JIT_ON ? "on" : "off", source, counter.calls,
           ok ? "PASS" : "FAIL");
    return ok;
}

static int check(JSContext *ctx, JSJITMode mode, const char *source,
                 int expected_calls, double expected_result, int stop_at)
{
    return check_loop(ctx, mode, source, expected_calls, expected_result,
                      stop_at, JS_UNDEFINED, NULL);
}

static int eval_true(JSContext *ctx, const char *source)
{
    JSValue result = JS_Eval(ctx, source, strlen(source), "check.js",
                             JS_EVAL_TYPE_GLOBAL);
    int ok = JS_IsBool(result) && JS_ToBool(ctx, result) == 1 &&
             !JS_HasException(ctx);
    JS_FreeValue(ctx, result);
    return ok;
}

static int check_array(JSContext *ctx, JSJITMode mode)
{
    static const char init[] = "var data = new Array(60000).fill(1); data";
    static const char change[] =
        "data.length = 64; var reads = 0;"
        "Object.defineProperty(data, 31, {get(){ reads++; return 9; }});";
    static const char verify[] = "dense(data, 64) === 72 && reads === 1";
    JSRuntime *rt = JS_GetRuntime(ctx);
    JSJITStats before, after;
    JSValue array = JS_Eval(ctx, init, sizeof(init) - 1, "array.js", JS_EVAL_TYPE_GLOBAL);
    int ok = JS_IsObject(array) &&
             check_loop(ctx, mode, "dense(data, 60000)", 12, 60016.5, 0,
                        array, NULL);
    JS_FreeValue(ctx, array);
    if (!ok)
        return 0;

    /* The getter converts the same array to slow storage, freeing the
       dense buffer. Reuse the compiled function after collection. */
    JSValue result = JS_Eval(ctx, change, sizeof(change) - 1, "array.js", JS_EVAL_TYPE_GLOBAL);
    ok = !JS_IsException(result);
    JS_FreeValue(ctx, result);
    if (!ok)
        return 0;
    JS_RunGC(rt);
    JS_GetJITStats(rt, &before);
    ok = eval_true(ctx, verify);
    JS_GetJITStats(rt, &after);
    if (mode == JS_JIT_ON)
        ok = ok && after.guard_misses > before.guard_misses;
    printf("jit=%s dense getter after GC %s\n",
           mode == JS_JIT_ON ? "on" : "off", ok ? "PASS" : "FAIL");
    return ok;
}

static int check_typed(JSContext *ctx, JSJITMode mode)
{
    static const char init[] =
        "var samples = new Float64Array(60001).fill(1).subarray(1); samples";
    JSRuntime *rt = JS_GetRuntime(ctx);
    JSJITStats before, after;
    JSValue buffer = JS_UNDEFINED;
    JSValue view = JS_Eval(ctx, init, sizeof(init) - 1, "typed.js",
                           JS_EVAL_TYPE_GLOBAL);
    size_t offset, length, stride, size;
    uint8_t *data;
    int ok = 0;
    if (!JS_IsObject(view))
        goto done;
    buffer = JS_GetTypedArrayBuffer(ctx, view, &offset, &length, &stride);
    if (!JS_IsObject(buffer))
        goto done;
    data = JS_GetArrayBuffer(ctx, &size, buffer);
    if (!data || stride != sizeof(double) || offset != stride ||
        length != 60000 * stride || size != offset + length)
        goto done;

    /* The view and fixed buffer stay live. The loop only reads numbers,
       and the interrupt callback modifies their bytes without entering JS. */
    JS_GetJITStats(rt, &before);
    if (!check_loop(ctx, mode, "typed(samples, 60000)", 12, 60016.75, 0,
                    JS_UNDEFINED, data + offset + 50000 * stride))
        goto done;
    JS_GetJITStats(rt, &after);
    if (mode == JS_JIT_ON && after.typed_loops <= before.typed_loops)
        goto done;

    /* The built-in length getter polls once in addition to the two
       branches per iteration. Cancellation and reentry preserve this. */
    before = after;
    if (!check(ctx, mode, "typedLength(samples)", 18, 60016.75, 0) ||
        !check(ctx, mode, "try { typedLength(samples) } catch (e) { -1 }", 3, 0, 3) ||
        !check(ctx, mode, "typedLength(samples)", 18, 60016.75, 0))
        goto done;
    JS_GetJITStats(rt, &after);
    if (mode == JS_JIT_ON && after.typed_loops <= before.typed_loops)
        goto done;

    /* An out-of-bounds index exits native code. A detached buffer must
       fail before reentry, even though the view still has the same class. */
    before = after;
    if (!eval_true(ctx, "Number.isNaN(typed(samples, 60001))"))
        goto done;
    JS_GetJITStats(rt, &after);
    if (mode == JS_JIT_ON && after.typed_exits <= before.typed_exits)
        goto done;
    JS_DetachArrayBuffer(ctx, buffer);
    JS_RunGC(rt);
    before = after;
    ok = eval_true(ctx, "samples.length === 0 && Number.isNaN(typed(samples, 64))");
    JS_GetJITStats(rt, &after);
    if (mode == JS_JIT_ON)
        ok = ok && after.guard_misses > before.guard_misses &&
             after.typed_exits == before.typed_exits;
done:
    JS_FreeValue(ctx, buffer);
    JS_FreeValue(ctx, view);
    printf("jit=%s typed bounds and detach after GC %s\n",
           mode == JS_JIT_ON ? "on" : "off", ok ? "PASS" : "FAIL");
    return ok;
}

static int check_shape(JSContext *ctx, JSJITMode mode)
{
    JSRuntime *rt = JS_GetRuntime(ctx);
    JSJITStats before, after;
    int ok = 0;
    if (!eval_true(ctx, "var point = {x: 1.25, y: 99}; true"))
        goto done;
    JS_GetJITStats(rt, &before);
    if (!check(ctx, mode, "field(point, 60000)", 12, 75000.25, 0))
        goto done;
    JS_GetJITStats(rt, &after);
    if (mode == JS_JIT_ON && after.shape_loops <= before.shape_loops)
        goto done;
    if (!check(ctx, mode, "try { field(point, 60000) } catch (e) { -1 }", 2, 0, 2))
        goto done;

    /* Replace the value in place and then put x at a different offset. */
    if (!eval_true(ctx, "point.x = 2.5; true"))
        goto done;
    JS_RunGC(rt);
    if (!check(ctx, mode, "field(point, 60000)", 12, 150000.25, 0) ||
        !eval_true(ctx, "field({y: 99, x: -1.5}, 64) === -95.75"))
        goto done;
    if (!eval_true(ctx, "var hits = 0;"
                   "Object.defineProperty(point, 'x', {get(){hits++; return 0.5;}});"
                   "true"))
        goto done;
    JS_RunGC(rt);
    JS_GetJITStats(rt, &before);
    ok = eval_true(ctx, "field(point, 64) === 32.25 && hits === 64");
    JS_GetJITStats(rt, &after);
    if (mode == JS_JIT_ON)
        ok = ok && after.guard_misses > before.guard_misses &&
             after.shape_misses > before.shape_misses;
done:
    printf("jit=%s object field and getter after GC %s\n",
           mode == JS_JIT_ON ? "on" : "off", ok ? "PASS" : "FAIL");
    return ok;
}

static int check_function(JSContext *ctx, JSJITMode mode)
{
    JSRuntime *rt = JS_GetRuntime(ctx);
    JSJITStats before, warm, after;
    int ok = 0;

    /* First install an entry version without taking any backedges. Then
       drop the receiver, collect it and exercise another field offset. */
    JS_GetJITStats(rt, &before);
    if (!eval_true(ctx, "var pos = {x: 1};"
                   "advance(pos, 0); advance(pos, 0); advance(pos, 0);"
                   "advance(pos, 0); advance(pos, 0) === 1") ||
        !eval_true(ctx, "pos = {pad: 17, x: 3}; true"))
        goto done;
    JS_RunGC(rt);
    JS_GetJITStats(rt, &warm);
    if (mode == JS_JIT_ON &&
        (warm.function_returns <= before.function_returns ||
         warm.store_loops <= before.store_loops || warm.iterations != before.iterations))
        goto done;
    if (!check(ctx, mode, "advance(pos, 60000)", 12, 60003, 0) ||
        !eval_true(ctx, "pos.x === 60003 && pos.pad === 17"))
        goto done;
    JS_GetJITStats(rt, &after);
    if (mode == JS_JIT_ON && (after.function_exits <= warm.function_exits ||
                              after.shape_extensions <= warm.shape_extensions))
        goto done;
    if (!check(ctx, mode, "try { advance(pos, 60000) } catch (e) { -1 }", 2, 0, 2) ||
        !eval_true(ctx, "var oldX = pos.x; oldX > 60003 && oldX < 120003"))
        goto done;
    JS_RunGC(rt);
    ok = eval_true(ctx, "advance(pos, 2) === oldX + 2 && pos.pad === 17");
    JS_GetJITStats(rt, &after);
    if (mode == JS_JIT_ON)
        ok = ok && after.function_returns > warm.function_returns;
    else
        ok = ok && after.function_entries == before.function_entries;
done:
    printf("jit=%s function entry, stores and GC %s\n",
           mode == JS_JIT_ON ? "on" : "off", ok ? "PASS" : "FAIL");
    return ok;
}

static int check_calls(JSContext *ctx, JSJITMode mode)
{
    JSRuntime *rt = JS_GetRuntime(ctx);
    JSJITStats before, after;
    int ok = 0;

    /* Every iteration polls on the test, call and backedge. The two
       branching callees poll once more, even after inlining. */
    JS_GetJITStats(rt, &before);
    if (!check(ctx, mode, "driveInline(60000, plusStep)", 18, 1800030000, 0) ||
        !check(ctx, mode, "driveBlock(60000, branchStep)", 24, 1800030000, 0) ||
        !check(ctx, mode, "try { driveBlock(60000, branchStep) } catch (e) { -1 }",
               2, 0, 2) ||
        !check(ctx, mode, "driveBlock(60000, branchStep)", 24, 1800030000, 0) ||
        !check(ctx, mode, "driveDirect(60000, largeStep)", 24, 1800030000, 0) ||
        !check(ctx, mode, "try { driveDirect(60000, largeStep) } catch (e) { -1 }",
               2, 0, 2) ||
        !check(ctx, mode, "driveDirect(60000, largeStep)", 24, 1800030000, 0))
        goto done;
    JS_GetJITStats(rt, &after);
    if (mode == JS_JIT_ON) {
        if (after.inlined_calls - before.inlined_calls < 150000 ||
            after.block_inlined_calls - before.block_inlined_calls < 100000 ||
            after.direct_calls - before.direct_calls < 100000)
            goto done;
    } else if (after.inlined_calls != before.inlined_calls ||
               after.direct_calls != before.direct_calls) {
        goto done;
    }

    /* Replace the only reference to a compiled target, collect it, then
       use a different function through the same captured binding. */
    JS_GetJITStats(rt, &before);
    if (!eval_true(ctx, "var pair = (function() {"
                   " var f = function(x){ if(x<0)return x-1; return x+1; };"
                   " return [function(x){return f(x)+0.5;}, function(next){f=next;}];"
                   "})(); pair[0](1); pair[0](1); pair[0](1); pair[0](1);"
                   "pair[0](1) === 2.5") ||
        !eval_true(ctx, "pair[1](null); true"))
        goto done;
    JS_RunGC(rt);
    if (!eval_true(ctx, "pair[1](function(x){return x*4;}); pair[0](3) === 12.5"))
        goto done;
    JS_GetJITStats(rt, &after);
    ok = mode == JS_JIT_OFF ||
         (after.block_inlined_calls > before.block_inlined_calls &&
          after.call_misses > before.call_misses);
done:
    printf("jit=%s direct and inlined calls, captured target after GC %s\n",
           mode == JS_JIT_ON ? "on" : "off", ok ? "PASS" : "FAIL");
    return ok;
}

typedef struct {
    JSValue receiver, point, replacement;
    JSAtom property, index;
    int calls, old_uses;
} FieldChange;

static int replace_field(JSContext *ctx, void *opaque)
{
    FieldChange *change = opaque;
    if (++change->calls != 2)
        return 0;
    /* Only access existing data slots on plain objects. The loop stores
       index just before loading the method or string. If the poll is inside
       a call, that invocation must still use the already loaded value. */
    JSValue value = JS_GetProperty(ctx, change->point, change->index);
    int32_t index;
    int ok = JS_IsNumber(value) && !JS_ToInt32(ctx, &index, value);
    JS_FreeValue(ctx, value);
    if (!ok)
        return 1;
    change->old_uses = index + 1;
    return JS_SetProperty(ctx, change->receiver, change->property,
                          JS_DupValue(ctx, change->replacement)) != 1;
}

typedef enum { CHANGE_METHOD, CHANGE_STRING, CHANGE_INLINED, CHANGE_TREE } ChangeKind;

static int check_field_change(JSContext *ctx, JSJITMode mode, ChangeKind kind)
{
    static const struct {
        const char *name, *setup, *script, *verify;
        int polls, old_value, new_value;
    } cases[] = {
        [CHANGE_METHOD] = {
            "method", "var receiver={k:1, step:oldStep}, sample={index:-1, x:2}; true",
            "driveMethod(receiver, sample, 60000)",
            "receiver.step === newStep && sample.index === 59999 &&"
            "driveMethod(receiver, sample, 64) === 832", 24, 3, 13
        },
        [CHANGE_STRING] = {
            "string", "var receiver={input:'A'.repeat(2)}, sample={index:-1}; true",
            "driveString(receiver, sample, 60000)",
            "sample.index === 59999 && driveString(receiver, sample, 64) === 16384", 18, 65, 256
        },
        [CHANGE_INLINED] = {
            /* Five polls per iteration. The two JS calls and charCodeAt
               must retain their original polls after inlining. */
            "inlined string", "var receiver={input:'A'.repeat(2), x:1, y:2},"
            "box={inner:receiver}, sample={index:-1}; true",
            "drivePaths(readCode, coords, box, sample, 60000)",
            "sample.index === 59999 && drivePaths(readCode, coords, box, sample, 64) === 16704",
            30, 70, 261
        },
        [CHANGE_TREE] = {
            /* Three JS calls, one charCodeAt, two loop branches. */
            "captured call chain", "var receiver={input:'AA'}, sample={index:-1}; true",
            "driveTree(tree, receiver, sample, 60000)",
            "sample.index === 59999 && driveTree(tree, receiver, sample, 64) === 16512",
            36, 67, 258
        },
    };
    const char *script = cases[kind].script;
    bool string = kind != CHANGE_METHOD;
    JSRuntime *rt = JS_GetRuntime(ctx);
    JSJITStats before, after;
    JSValue global = JS_GetGlobalObject(ctx);
    FieldChange change;
    double number;
    int ok = 0;
    if (!eval_true(ctx, cases[kind].setup)) {
        JS_FreeValue(ctx, global);
        return 0;
    }
    change = (FieldChange){
        .receiver = JS_GetPropertyStr(ctx, global, "receiver"),
        .point = JS_GetPropertyStr(ctx, global, "sample"),
        .replacement = string ? JS_NewString(ctx, "\xc4\x80\xc4\x80") : // U+0100 twice
                                JS_GetPropertyStr(ctx, global, "newStep"),
        .property = JS_NewAtom(ctx, string ? "input" : "step"),
        .index = JS_NewAtom(ctx, "index"),
    };
    JS_FreeValue(ctx, global);
    JS_GetJITStats(rt, &before);
    JS_SetInterruptHandler(rt, replace_field, &change);
    JSValue result = JS_Eval(ctx, script, strlen(script), "replace.js", JS_EVAL_TYPE_GLOBAL);
    JS_SetInterruptHandler(rt, NULL, NULL);
    JS_GetJITStats(rt, &after);
    ok = JS_IsNumber(result) && !JS_ToFloat64(ctx, &number, result) &&
         change.calls == cases[kind].polls && change.old_uses > 0 && change.old_uses < 60000 &&
         number == cases[kind].old_value * change.old_uses +
                   cases[kind].new_value * (60000 - change.old_uses);
    JS_FreeValue(ctx, result);
    JS_FreeValue(ctx, change.receiver);
    JS_FreeValue(ctx, change.point);
    JS_FreeValue(ctx, change.replacement);
    JS_FreeAtom(ctx, change.property);
    JS_FreeAtom(ctx, change.index);
    if (string) {
        if (mode == JS_JIT_ON)
            ok = ok && after.string_ops > before.string_ops && after.interrupts > before.interrupts;
        else
            ok = ok && after.string_ops == before.string_ops;
    } else if (mode == JS_JIT_ON) {
        ok = ok && after.block_inlined_calls > before.block_inlined_calls &&
             after.object_calls > before.object_calls && after.method_calls > before.method_calls &&
             after.method_misses > before.method_misses;
    } else {
        ok = ok && after.method_calls == before.method_calls;
    }
    if (kind == CHANGE_INLINED) {
        if (mode == JS_JIT_ON)
            ok = ok && after.string_inlined_calls - before.string_inlined_calls > 50000 &&
                 after.nested_inlined_calls - before.nested_inlined_calls > 50000;
        else
            ok = ok && after.inlined_calls == before.inlined_calls;
    }
    if (kind == CHANGE_TREE && mode == JS_JIT_ON)
        ok = ok && after.string_inlined_calls - before.string_inlined_calls > 150000;
    JS_RunGC(rt);
    ok = ok && eval_true(ctx, cases[kind].verify);
    if (kind == CHANGE_INLINED)
        ok = ok && check(ctx, mode, "try { drivePaths(readCode, coords, box, sample, 60000) }"
                         " catch (e) { -1 }", 2, 0, 2);
    printf("jit=%s %s replaced at poll, old uses=%d calls=%d %s\n",
           mode == JS_JIT_ON ? "on" : "off", cases[kind].name,
           change.old_uses, change.calls,
           ok ? "PASS" : "FAIL");
    return ok;
}

static int check_walk(JSContext *ctx, JSJITMode mode)
{
    static const char init[] =
        "var head=null; for(var i=0;i<30000;i++) head={x:1,next:head}; true";
    JSRuntime *rt = JS_GetRuntime(ctx);
    JSJITStats before, after;
    int ok;
    /* walkOnce clears the global, so its local is the only root of the
       remaining suffix. Replacing it at a poll can release the old chain. */
    if (!eval_true(ctx, init))
        return 0;
    JS_GetJITStats(rt, &before);
    if (!check(ctx, mode, "walkOnce()", 6, 30000, 0))
        return 0;
    JS_GetJITStats(rt, &after);
    if (mode == JS_JIT_ON && after.nested_reads <= before.nested_reads)
        return 0;
    ok = eval_true(ctx, init) &&
         check(ctx, mode, "try { walkOnce() } catch (e) { -1 }", 2, 0, 2);
    JS_RunGC(rt);
    return ok && eval_true(ctx, "head === null");
}

static int check_html_dda(JSContext *ctx, JSJITMode mode)
{
    JSRuntime *rt = JS_GetRuntime(ctx);
    JSJITStats before, warm, after;
    JSValue global, tagged;
    int ok;
    if (!eval_true(ctx, "var tagged={x:1000,next:null}, list=tagged;"
                   "for(var j=0;j<64;j++) list={x:1,next:list}; true"))
        return 0;
    JS_GetJITStats(rt, &before);
    if (!eval_true(ctx, "truth(tagged); truth(tagged); truth(tagged); truth(tagged) === 1"))
        return 0;
    JS_GetJITStats(rt, &warm);
    global = JS_GetGlobalObject(ctx);
    tagged = JS_GetPropertyStr(ctx, global, "tagged");
    JS_FreeValue(ctx, global);
    /* This changes the truth value without changing the object shape.
       Check the argument guard and the guard on a dynamic next link. */
    JS_SetIsHTMLDDA(ctx, tagged);
    JS_FreeValue(ctx, tagged);
    ok = eval_true(ctx, "truth(tagged) === 0 && walkTagged(list) === 64");
    JS_GetJITStats(rt, &after);
    if (mode == JS_JIT_ON)
        ok = ok && warm.function_returns > before.function_returns &&
             after.nested_reads > warm.nested_reads && after.iterations > warm.iterations;
    printf("jit=%s HTMLDDA argument and list terminator %s\n",
           mode == JS_JIT_ON ? "on" : "off", ok ? "PASS" : "FAIL");
    return ok;
}

static int test_mode(JSContext *ctx, JSJITMode mode)
{
    JSRuntime *rt = JS_GetRuntime(ctx);
    if (!JS_SetJITMode(rt, mode))
        return 0;
    JS_SetJITThreshold(rt, 4);
    /* One callback every 10000 polls. sum uses two branches per iteration.
       In split, the extra goto on even i raises the average to 3.5. */
    return check(ctx, mode, "sum(60000)", 12, 1799970000, 0) &&
           check(ctx, mode, "nested(600,100)", 12, 2970000, 0) &&
           check(ctx, mode, "try { nested(600,100) } catch (e) { -1 }", 2, 0, 2) &&
           check(ctx, mode, "nested(600,100)", 12, 2970000, 0) &&
           check(ctx, mode, "split(60000)", 21, -30000, 0) &&
           check(ctx, mode, "try { split(60000) } catch (e) { -1 }", 2, 0, 2) &&
           check(ctx, mode, "split(60000)", 21, -30000, 0) &&
           check(ctx, mode, "frac(60000, 0.5)", 12, 30000.25, 0) &&
           check(ctx, mode, "try { frac(60000, 0.5) } catch (e) { -1 }", 2, 0, 2) &&
           check(ctx, mode, "frac(60000, -0.5)", 12, -29999.75, 0) &&
           check_array(ctx, mode) && check_typed(ctx, mode) &&
           check_shape(ctx, mode) && check_function(ctx, mode) &&
           check_calls(ctx, mode) && check_field_change(ctx, mode, CHANGE_METHOD) &&
           check_field_change(ctx, mode, CHANGE_STRING) && check_walk(ctx, mode) &&
           check_html_dda(ctx, mode) && check_field_change(ctx, mode, CHANGE_INLINED) &&
           check_field_change(ctx, mode, CHANGE_TREE);
}

int main(void)
{
    static const char source[] =
        "function sum(n) { var s=0; for(var i=0;i<n;i++)s+=i; return s; }"
        "function nested(n,m) { var s=0; for(var i=0;i<n;i++)"
        " for(var j=0;j<m;j++)s+=j; return s; }"
        "function frac(n,x) { var s=0.25; for(var i=0;i<n;i++)s+=x; return s; }"
        "function dense(a,n) { var s=0; for(var i=0;i<n;i++)s+=a[i]; return s; }"
        "function typed(a,n) { var s=0.25; for(var i=0;i<n;i++)s+=a[i]; return s; }"
        "function typedLength(a) { var s=0.25; for(var i=0;i<a.length;i++)s+=a[i]; return s; }"
        "function field(p,n) { var s=0.25; for(var i=0;i<n;i++)s+=p.x; return s; }"
        "function advance(p,n) { var i=0; while(i<n){p.x+=1; i++;} return p.x; }"
        "function plusStep(x,y) { return x+y; }"
        "function branchStep(x,y) { if(x<0)return x-y; return x+y; }"
        "function largeStep(x,y) { if(x<0){var d=x-x;"
        " return x-y+d+d+d+d+d+d+d+d+d+d+d+d+d+d+d+d+d+d+d+d;} return x+y; }"
        "function driveInline(n,f) { var s=0; for(var i=0;i<n;i++)s+=f(i,1); return s; }"
        "function driveBlock(n,f) { var s=0; for(var i=0;i<n;i++)s+=f(i,1); return s; }"
        "function driveDirect(n,f) { var s=0; for(var i=0;i<n;i++)s+=f(i,1); return s; }"
        "function oldStep(p) { if(p.x<0)return this.k-p.x; return this.k+p.x; }"
        "function newStep(p) { if(p.x<0)return this.k-p.x; return this.k+p.x+10; }"
        "function driveMethod(o,p,n) { var s=0; for(var i=0;i<n;i++) {"
        " p.index=i; s+=o.step(p); } return s; }"
        "function driveString(o,p,n) { var s=0; for(var i=0;i<n;i++) {"
        " p.index=i; s+=o.input.charCodeAt(i&1); } return s; }"
        "function readCode(s,i) { return s.length+s.charCodeAt(i); }"
        "function coords(b) { return b.inner.x+b.inner.y; }"
        "function drivePaths(read,score,b,p,n) { var s=0; for(var i=0;i<n;i++) {"
        " p.index=i; s+=read(b.inner.input,i&1)+score(b); } return s; }"
        "var tree=(function(){"
        " function at(i,s){return s.charCodeAt(i);}"
        " function middle(s,i){return at(i,s)+1;}"
        " return function(i,s){return middle(s,i)+1;};})();"
        "function driveTree(f,o,p,n) { var s=0; for(var i=0;i<n;i++) {"
        " p.index=i; s+=f(i&1,o.input); } return s; }"
        "function walkOnce() { var p=head, sum=0; head=null;"
        " while(p){ sum+=p.x; p=p.next; } return sum; }"
        "function truth(p) { if(p)return 1; return 0; }"
        "function walkTagged(p0) { var p=p0, sum=0;"
        " while(p){ sum+=p.x; p=p.next; } return sum; }"
        "function split(n) { var s=0; for(var i=0;i<n;i++) {"
        " if ((i&1)<1) s+=1; else s-=2; } return s; }";
    JSRuntime *rt = JS_NewRuntime();
    if (!rt)
        return 1;
    JSContext *ctx = JS_NewContext(rt);
    int ok = 0;
    if (ctx) {
        JSJITStats stats;
        JSValue init = JS_Eval(ctx, source, sizeof(source) - 1, "init",
                               JS_EVAL_TYPE_GLOBAL);
        ok = !JS_IsException(init);
        JS_FreeValue(ctx, init);
        ok = ok && test_mode(ctx, JS_JIT_OFF) && test_mode(ctx, JS_JIT_ON);
        /* Turning the JIT off must also bypass already compiled code. */
        ok = ok && JS_SetJITMode(rt, JS_JIT_OFF) &&
             check(ctx, JS_JIT_OFF, "sum(60000)", 12, 1799970000, 0) &&
             check_function(ctx, JS_JIT_OFF) && check_calls(ctx, JS_JIT_OFF) &&
             check_field_change(ctx, JS_JIT_OFF, CHANGE_METHOD) &&
             check_field_change(ctx, JS_JIT_OFF, CHANGE_STRING) &&
             check_field_change(ctx, JS_JIT_OFF, CHANGE_INLINED) &&
             check_field_change(ctx, JS_JIT_OFF, CHANGE_TREE);
        JS_FreeContext(ctx);
        JS_RunGC(rt);
        JS_GetJITStats(rt, &stats);
        if (stats.active_code_bytes != 0) {
            fprintf(stderr, "Compiled code survived context teardown\n");
            ok = 0;
        }
    }
    JS_FreeRuntime(rt);
    return !ok;
}

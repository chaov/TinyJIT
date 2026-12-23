/* Run "jit-soak seconds 259200 10 8421 >soak.jsonl" for three days.
   Replay a prefix with "jit-soak rounds N 100 8421". One round uses
   identical inputs on two persistent runtimes, one always interpreting. */
#define _POSIX_C_SOURCE 200809L
#include <inttypes.h>
#include <signal.h>
#include <stdlib.h>
#include <time.h>
#include "quickjs.h"

enum { CACHE_BYTES = 256 * 1024, HEAP_SLACK = 1024 * 1024 };
static volatile sig_atomic_t stopped;

static const char program[] =
    "(() => {"
    "  let checksum = 0;"
    "  function point(x,y) { return {x:x+1, y:y*0.5}; }"
    "  function clip(s,a,b) { return s.slice(a,b); }"
    "  function read(o,i) { return o.p.x + o.s.charCodeAt(i); }"
    "  function sum(o,n) {"
    "    let value=0;"
    "    for(let i=0; i<n; ++i) value+=read(o,i&7);"
    "    return value;"
    "  }"
    "  function mix(a,b,n) {"
    "    let v=0;"
    "    for(let i=0; i<n; ++i) {"
    "      let j=i&63;"
    "      b[j]+=a[j]*0.125;"
    "      v+=b[j];"
    "    }"
    "    return v;"
    "  }"
    "  function count(n) { let v=0; for(let i=0;i<n;i++) v+=i&255; return v; }"
    "  return (x,task) => {"
    "    let k=x&63, n=256+(x&1023);"
    "    if(task===1) throw new RangeError('input '+x);"
    "    if(task===2) return count(100000);"
    "    let a=Array.from({length:64},(_,i)=>(x+i)&255), b=new Float64Array(64);"
    "    let s=(x&1)?'abcde123456789':'ab\\u4e2ddef123456789';"
    "    let text=clip(s,(k&7)-3,(x>>>8)&15), p=point(k,x);"
    "    let hits=0, o={p,s};"
    "    o.self=o;" /* Collect a cycle, even when the getter captures the frame. */
    "    if(k===0) Object.defineProperty(o,'p',{get(){++hits;return p;}});"
    "    if(k===1) o.p={y:k,x:x+0.25};"
    "    if(k===2) o.s='short';"
    "    let v=sum(o,n), w=mix(a,b,n), z=count(n);"
    "    if(k===3) {" /* Reclaim ephemeral bytecode and its native code. */
    "      let f=new Function('x','return x+'+n);"
    "      for(let i=0;i<16;i++) z+=f(i);"
    "    }"
    "    checksum=(checksum+z+x)|0;"
    "    return [checksum,text,p.x,p.y,hits,v,w,b[k]].join(',');"
    "  };"
    "})()";

typedef struct {
    JSRuntime *rt;
    JSContext *ctx;
    JSValue run;
    int countdown;
    uint64_t throws, cancellations;
    int64_t baseline, heap;
} VM;

static void request_stop(int sig)
{
    (void)sig;
    stopped = 1;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static int interrupt(JSContext *ctx, void *opaque)
{
    VM *vm = opaque;
    (void)ctx;
    return vm->countdown && --vm->countdown == 0;
}

static int64_t heap_bytes(VM *vm)
{
    JSMemoryUsage usage;
    JSJITStats stats;
    JS_RunGC(vm->rt);
    JS_ComputeMemoryUsage(vm->rt, &usage);
    JS_GetJITStats(vm->rt, &stats);
    return usage.malloc_size - (int64_t)stats.mapped_bytes;
}

static bool start_vm(VM *vm, JSJITMode mode)
{
    vm->rt = JS_NewRuntime();
    if (!vm->rt || !JS_SetJITMode(vm->rt, mode))
        return false;
    JS_SetMemoryLimit(vm->rt, 16 * 1024 * 1024);
    JS_SetJITThreshold(vm->rt, 8);
    JS_SetJITCacheLimit(vm->rt, CACHE_BYTES);
    JS_SetInterruptHandler(vm->rt, interrupt, vm);
    vm->ctx = JS_NewContext(vm->rt);
    if (!vm->ctx)
        return false;
    vm->run = JS_Eval(vm->ctx, program, sizeof(program) - 1, "soak.js", JS_EVAL_TYPE_GLOBAL);
    vm->baseline = heap_bytes(vm);
    return JS_IsFunction(vm->ctx, vm->run);
}

static void close_vm(VM *vm)
{
    if (vm->ctx) {
        JS_FreeValue(vm->ctx, vm->run);
        JS_FreeContext(vm->ctx);
    }
    if (vm->rt)
        JS_FreeRuntime(vm->rt);
}

/* Consume expected exceptions. The next invocation must succeed on the
   same context and observe exactly the same running checksum. */
static const char *invoke(VM *vm, uint32_t x, int task)
{
    JSContext *ctx = vm->ctx;
    JSValue args[] = {JS_NewUint32(ctx, x), JS_NewInt32(ctx, task)};
    vm->countdown = task == 2 ? 2 : 0;
    JSValue value = JS_Call(ctx, vm->run, JS_UNDEFINED, 2, args);
    bool threw = JS_IsException(value);
    if (threw)
        value = JS_GetException(ctx);
    bool ok = !task ? !threw && JS_IsString(value)
                    : threw && JS_IsError(value) && JS_IsUncatchableError(value) == (task == 2);
    const char *result = ok && !vm->countdown ? JS_ToCString(ctx, value) : NULL;
    JS_FreeValue(ctx, value);
    return result;
}

static bool compare(VM *ref, VM *jit, uint32_t x, int task)
{
    const char *a = invoke(ref, x, task);
    const char *b = invoke(jit, x, task);
    bool ok = a && b && !strcmp(a, b) && !JS_HasException(ref->ctx) && !JS_HasException(jit->ctx);
    if (!ok)
        fprintf(stderr, "input=%" PRIu32 " task=%d interpreter=%s candidate=%s\n",
                x, task, a ? a : "<unexpected>", b ? b : "<unexpected>");
    JS_FreeCString(ref->ctx, a);
    JS_FreeCString(jit->ctx, b);
    return ok;
}

static bool checkpoint(VM *ref, VM *jit, bool flush, JSJITStats *s)
{
    ref->heap = heap_bytes(ref);
    jit->heap = heap_bytes(jit);
    JSJITStats reference;
    JS_GetJITStats(ref->rt, &reference);
    JS_GetJITStats(jit->rt, s);
    if (reference.entries || reference.compiled || reference.mapped_bytes)
        return false;
    if (flush) {
        JSJITStats empty;
        JS_SetJITCacheLimit(jit->rt, 0);
        JS_GetJITStats(jit->rt, &empty);
        JS_SetJITCacheLimit(jit->rt, CACHE_BYTES);
        if (empty.mapped_bytes || empty.active_code_bytes)
            return false;
    }
    return ref->heap <= ref->baseline + HEAP_SLACK && jit->heap <= jit->baseline + HEAP_SLACK &&
           s->peak_mapped_bytes <= CACHE_BYTES && s->active_code_bytes <= s->mapped_bytes &&
           s->iterations && !s->compile_failures &&
           s->function_entries == s->function_returns + s->function_exits;
}

static bool report(const char *status, double elapsed, uint32_t seed, uint64_t rounds,
                   const VM *ref, const VM *jit, const JSJITStats *s)
{
    return printf("{\"status\":\"%s\",\"elapsed\":%.3f,\"seed\":%" PRIu32 ",\"rounds\":%" PRIu64
                  ",\"throw_recoveries\":%" PRIu64 ",\"interrupt_recoveries\":%" PRIu64
                  ",\"ref_heap\":%" PRId64 ",\"jit_heap\":%" PRId64 ",\"mapped\":%" PRIu64
                  ",\"peak_mapped\":%" PRIu64 ",\"evictions\":%" PRIu64 ",\"compiled\":%" PRIu64
                  ",\"failures\":%" PRIu64 ",\"iterations\":%" PRIu64 ",\"interrupts\":%" PRIu64
                  ",\"inlined\":%" PRIu64 ",\"objects\":%" PRIu64 ",\"slices\":%" PRIu64 "}\n",
                  status, elapsed, seed, rounds, jit->throws, jit->cancellations,
                  ref->heap, jit->heap, s->mapped_bytes,
                  s->peak_mapped_bytes, s->cache_evictions, s->compiled, s->compile_failures,
                  s->iterations, s->interrupts, s->inlined_calls, s->objects_created,
                  s->slices_created) > 0 && fflush(stdout) == 0;
}

static uint32_t number(const char *text)
{
    char *end;
    unsigned long n = strtoul(text, &end, 10);
    return text[0] >= '0' && text[0] <= '9' && !*end && n <= UINT32_MAX ? (uint32_t)n : 0;
}

int main(int argc, char **argv)
{
    bool timed = argc >= 2 && !strcmp(argv[1], "seconds");
    uint32_t limit = argc >= 3 ? number(argv[2]) : 0;
    uint32_t duty = argc >= 4 ? number(argv[3]) : 10;
    uint32_t seed = argc >= 5 ? number(argv[4]) : 8421, x = seed;
    if (!limit || (!timed && strcmp(argv[1], "rounds")) || !duty || duty > 100 || !seed || argc > 5) {
        fprintf(stderr, "usage: %s seconds|rounds N [duty_percent [seed]]\n", argv[0]);
        return 2;
    }
    signal(SIGINT, request_stop);
    signal(SIGTERM, request_stop);
    VM ref = {0}, jit = {0};
    JSJITStats stats = {0};
    bool ok = start_vm(&ref, JS_JIT_OFF) && start_vm(&jit, JS_JIT_ON);
    double start = now(), next = start;
    uint64_t n = 0;
    while (ok && !stopped && (timed ? now() - start < limit : n < limit)) {
        double tick = now();
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        JSJITMode mode = n % 16 == 7 ? JS_JIT_OFF : n % 16 == 11 ? JS_JIT_PROFILE : JS_JIT_ON;
        int task = n % 32 == 0 ? 1 : n % 32 == 1 ? 2 : 0;
        if (mode != JS_JIT_ON)
            JS_GetJITStats(jit.rt, &stats);
        ok = JS_SetJITMode(jit.rt, mode) && (!task || compare(&ref, &jit, x, task)) &&
             compare(&ref, &jit, x, 0);
        if (ok && mode != JS_JIT_ON) {
            JSJITStats after;
            JS_GetJITStats(jit.rt, &after);
            ok = stats.entries == after.entries && stats.compiled == after.compiled &&
                 (stats.calls != after.calls) == (mode == JS_JIT_PROFILE);
        }
        n++;
        jit.throws += ok && task == 1;
        jit.cancellations += ok && task == 2;
        bool sample = now() >= next;
        if (ok && (n % 64 == 0 || sample))
            ok = checkpoint(&ref, &jit, n % 512 == 0, &stats);
        if (ok && sample) {
            ok = report("running", now() - start, seed, n, &ref, &jit, &stats);
            next = now() + 60;
        }
        /* Throttle both engines together. Never catch up after a pause. */
        double rest = (now() - tick) * (100 - duty) / duty;
        if (timed && rest > limit - (now() - start))
            rest = limit - (now() - start);
        if (rest > 0 && !stopped && ok) {
            struct timespec ts = {(time_t)rest, (long)((rest - (time_t)rest) * 1e9)};
            nanosleep(&ts, NULL);
        }
    }
    if (ref.ctx && jit.ctx && n)
        ok = checkpoint(&ref, &jit, false, &stats) && ok;
    if (!ok)
        fprintf(stderr, "seed=%" PRIu32 " round=%" PRIu64 " input=%" PRIu32 "\n", seed, n, x);
    close_vm(&jit);
    close_vm(&ref);
    if (!report(!ok ? "failed" : stopped ? "stopped" : "done", now() - start, seed, n,
                &ref, &jit, &stats))
        return 1;
    return !ok ? 1 : stopped ? 130 : 0;
}

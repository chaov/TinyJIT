/*
 * QuickJS stand alone interpreter
 *
 * Copyright (c) 2017-2021 Fabrice Bellard
 * Copyright (c) 2017-2021 Charlie Gordon
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <inttypes.h>
#include <string.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <time.h>

#include "cutils.h"
#include "quickjs.h"
#include "quickjs-libc.h"

#ifdef QJS_USE_MIMALLOC
#include <mimalloc.h>
#endif

extern const uint8_t qjsc_repl[];
extern const uint32_t qjsc_repl_size;
extern const uint8_t qjsc_standalone[];
extern const uint32_t qjsc_standalone_size;

#if defined(EMSCRIPTEN) || defined(__wasi__)
// Standalone executables (the --compile option and detecting/running an
// executable with appended bytecode) can't work in these environments.
#define emscripten_or_wasi 1
#else
#define emscripten_or_wasi 0
#endif

static int qjs__argc;
static char **qjs__argv;

// Must match standalone.js
#define TRAILER_SIZE 12
static const char trailer_magic[] = "quickjs2";
static const int trailer_magic_size = sizeof(trailer_magic) - 1;
static const int trailer_size = TRAILER_SIZE;

static bool is_standalone(const char *exe)
{
    FILE *exe_f = fopen(exe, "rb");
    if (!exe_f)
        return false;
    if (fseek(exe_f, -trailer_size, SEEK_END) < 0)
        goto fail;
    uint8_t buf[TRAILER_SIZE];
    if (fread(buf, 1, trailer_size, exe_f) != trailer_size)
        goto fail;
    fclose(exe_f);
    return !memcmp(buf, trailer_magic, trailer_magic_size);
fail:
    fclose(exe_f);
    return false;
}

static JSValue load_standalone_module(JSContext *ctx)
{
    JSModuleDef *m;
    JSValue obj, val;
    obj = JS_ReadObject(ctx, qjsc_standalone, qjsc_standalone_size, JS_READ_OBJ_BYTECODE);
    if (JS_IsException(obj))
        goto exception;
    assert(JS_VALUE_GET_TAG(obj) == JS_TAG_MODULE);
    if (JS_ResolveModule(ctx, obj) < 0) {
        JS_FreeValue(ctx, obj);
        goto exception;
    }
    if (js_module_set_import_meta(ctx, obj, false, true) < 0) {
        JS_FreeValue(ctx, obj);
        goto exception;
    }
    val = JS_EvalFunction(ctx, JS_DupValue(ctx, obj));
    val = js_std_await(ctx, val);

    if (JS_IsException(val)) {
        JS_FreeValue(ctx, obj);
    exception:
        js_std_dump_error(ctx);
        exit(1);
    }
    JS_FreeValue(ctx, val);

    m = JS_VALUE_GET_PTR(obj);
    JS_FreeValue(ctx, obj);
    return JS_GetModuleNamespace(ctx, m);
}

static int eval_buf(JSContext *ctx, const void *buf, int buf_len,
                    const char *filename, int eval_flags)
{
    bool use_realpath;
    JSValue val;
    int ret;

    if ((eval_flags & JS_EVAL_TYPE_MASK) == JS_EVAL_TYPE_MODULE) {
        /* for the modules, we compile then run to be able to set
           import.meta */
        val = JS_Eval(ctx, buf, buf_len, filename,
                      eval_flags | JS_EVAL_FLAG_COMPILE_ONLY);
        if (!JS_IsException(val)) {
            // ex. "<cmdline>" pr "/dev/stdin"
            use_realpath =
                !(*filename == '<' || !strncmp(filename, "/dev/", 5));
            if (js_module_set_import_meta(ctx, val, use_realpath, true) < 0) {
                js_std_dump_error(ctx);
                ret = -1;
                goto end;
            }
            val = JS_EvalFunction(ctx, val);
        }
        val = js_std_await(ctx, val);
    } else {
        val = JS_Eval(ctx, buf, buf_len, filename, eval_flags);
    }
    if (JS_IsException(val)) {
        js_std_dump_error(ctx);
        ret = -1;
    } else {
        ret = 0;
    }
end:
    JS_FreeValue(ctx, val);
    return ret;
}

static void js_dynamic_import(JSContext *ctx, const char *basename,
                              const char *filename, JSValue token,
                              JSValueConst attributes, void *opaque)
{
    JSValue exception, promise;

    exception = JS_UNDEFINED;
    promise = JS_LoadModule(ctx, basename, filename, attributes);
    if (JS_IsException(promise))
        exception = JS_GetException(ctx);
    if (JS_FinishDynamicImport(ctx, token, promise, exception))
        js_std_dump_error(ctx);
}

static void *slurp(JSContext *ctx, const char *filename, FILE *stream,
                   size_t *plen)
{
    size_t n, len;
    char *p, *buf, tmp[8192];

    buf = NULL;
    len = 0;
    do {
        n = fread(tmp, 1, sizeof(tmp), stream);
        if (ferror(stream)) {
            perror(filename);
            goto fail;
        }
        p = js_realloc(ctx, buf, len + n + 1);
        if (!p) {
            js_std_dump_error(ctx);
            goto fail;
        }
        memcpy(&p[len], tmp, n);
        buf = p;
        len += n;
        buf[len] = '\0';
    } while (n == sizeof(tmp));
    *plen = len;
    return buf;
fail:
    js_free(ctx, buf);
    return NULL;
}

static int eval_stream(JSContext *ctx, const char *filename, FILE *stream,
                       int module)
{
    int ret, eval_flags;
    size_t len;
    char *buf;

    buf = slurp(ctx, filename, stream, &len);
    if (!buf)
        return -1;
    if (module < 0)
        module = js__has_suffix(filename, ".mjs") || JS_DetectModule(buf, len);
    eval_flags = JS_EVAL_TYPE_GLOBAL;
    if (module)
        eval_flags = JS_EVAL_TYPE_MODULE;
    ret = eval_buf(ctx, buf, len, filename, eval_flags);
    js_free(ctx, buf);
    return ret;
}

static int eval_file(JSContext *ctx, const char *filename, int module)
{
    FILE *stream;
    int ret;

    stream = fopen(filename, "rb");
    if (!stream) {
        perror(filename);
        exit(1);
    }
    ret = eval_stream(ctx, filename, stream, module);
    fclose(stream);
    return ret;
}

static int64_t parse_limit(const char *arg) {
    char *p;
    unsigned long unit = 1024; /* default to traditional KB */
    double d = strtod(arg, &p);

    if (p == arg) {
        fprintf(stderr, "Invalid limit: %s\n", arg);
        return -1;
    }

    if (*p) {
        switch (*p++) {
        case 'b': case 'B': unit = 1UL <<  0; break;
        case 'k': case 'K': unit = 1UL << 10; break; /* IEC kibibytes */
        case 'm': case 'M': unit = 1UL << 20; break; /* IEC mebibytes */
        case 'g': case 'G': unit = 1UL << 30; break; /* IEC gigibytes */
        default:
            fprintf(stderr, "Invalid limit: %s, unrecognized suffix, only k,m,g are allowed\n", arg);
            return -1;
        }
        if (*p) {
            fprintf(stderr, "Invalid limit: %s, only one suffix allowed\n", arg);
            return -1;
        }
    }

    return (int64_t)(d * unit);
}

static bool parse_jit_number(const char *arg, uint32_t *value)
{
    uint64_t n = 0;
    if (!arg || !*arg)
        return false;
    while (*arg) {
        if (*arg < '0' || *arg > '9')
            return 0;
        n = n * 10 + (*arg++ - '0');
        if (n > UINT32_MAX)
            return 0;
    }
    *value = (uint32_t)n;
    return true;
}

static void dump_jit_stats(JSRuntime *rt)
{
    JSJITStats s;
    JS_GetJITStats(rt, &s);
    fprintf(stderr, "JIT {\"calls\":%" PRIu64 ",\"backedges\":%" PRIu64
            ",\"compiled\":%" PRIu64 ",\"entries\":%" PRIu64
            ",\"iterations\":%" PRIu64 ",\"overflows\":%" PRIu64
            ",\"guard_misses\":%" PRIu64 ",\"interrupts\":%" PRIu64
            ",\"unsupported\":%" PRIu64 ",\"code_bytes\":%" PRIu64
            ",\"compile_ns\":%" PRIu64 ",\"feedback_samples\":%" PRIu64
            ",\"int_samples\":%" PRIu64 ",\"branches\":%" PRIu64
            ",\"branches_taken\":%" PRIu64 ",\"compile_failures\":%" PRIu64
            ",\"active_code_bytes\":%" PRIu64 ",\"peak_code_bytes\":%" PRIu64
            ",\"float_loops\":%" PRIu64 ",\"array_loops\":%" PRIu64
            ",\"array_exits\":%" PRIu64 ",\"typed_loops\":%" PRIu64
            ",\"typed_exits\":%" PRIu64 ",\"shape_loops\":%" PRIu64
            ",\"shape_misses\":%" PRIu64 ",\"function_compiled\":%" PRIu64
            ",\"function_entries\":%" PRIu64 ",\"function_returns\":%" PRIu64
            ",\"function_exits\":%" PRIu64 ",\"shape_extensions\":%" PRIu64
            ",\"store_loops\":%" PRIu64 ",\"function_skips\":%" PRIu64
            ",\"direct_sites\":%" PRIu64 ",\"inline_sites\":%" PRIu64
            ",\"direct_calls\":%" PRIu64 ",\"inlined_calls\":%" PRIu64
            ",\"call_misses\":%" PRIu64 ",\"call_exits\":%" PRIu64
            ",\"unboxed_args\":%" PRIu64 ",\"unboxed_returns\":%" PRIu64
            ",\"block_inline_sites\":%" PRIu64 ",\"block_inlined_calls\":%" PRIu64
            ",\"object_calls\":%" PRIu64 ",\"method_calls\":%" PRIu64
            ",\"method_misses\":%" PRIu64 ",\"intrinsic_calls\":%" PRIu64
            ",\"partial_compiled\":%" PRIu64 ",\"partial_entries\":%" PRIu64
            ",\"partial_returns\":%" PRIu64 ",\"partial_exits\":%" PRIu64
            ",\"string_ops\":%" PRIu64 ",\"nested_reads\":%" PRIu64
            ",\"string_inlined_calls\":%" PRIu64 ",\"nested_inlined_calls\":%" PRIu64
            ",\"hot_path_exits\":%" PRIu64 ",\"hot_path_skips\":%" PRIu64
            ",\"compile_attempts\":%" PRIu64 ",\"budget_skips\":%" PRIu64
            ",\"cache_evictions\":%" PRIu64 ",\"mapped_bytes\":%" PRIu64
            ",\"peak_mapped_bytes\":%" PRIu64 ",\"object_sites\":%" PRIu64
            ",\"objects_created\":%" PRIu64 ",\"slice_sites\":%" PRIu64
            ",\"slices_created\":%" PRIu64 ",\"runtime_calls\":%" PRIu64
            ",\"runtime_errors\":%" PRIu64 ",\"deep_inline_sites\":%" PRIu64
            ",\"virtual_argument_sites\":%" PRIu64 ",\"elided_allocations\":%" PRIu64
            ",\"baseline_compiled\":%" PRIu64 ",\"baseline_entries\":%" PRIu64
            ",\"baseline_bytes\":%" PRIu64 "}\n",
            s.calls, s.backedges, s.compiled, s.entries, s.iterations, s.overflows,
            s.guard_misses, s.interrupts, s.unsupported, s.code_bytes, s.compile_ns,
            s.feedback_samples, s.int_samples, s.branches, s.branches_taken,
            s.compile_failures, s.active_code_bytes, s.peak_code_bytes,
            s.float_loops, s.array_loops, s.array_exits, s.typed_loops,
            s.typed_exits, s.shape_loops, s.shape_misses, s.function_compiled,
            s.function_entries, s.function_returns, s.function_exits,
            s.shape_extensions, s.store_loops, s.function_skips,
            s.direct_sites, s.inline_sites, s.direct_calls, s.inlined_calls,
            s.call_misses, s.call_exits, s.unboxed_args, s.unboxed_returns,
            s.block_inline_sites, s.block_inlined_calls, s.object_calls, s.method_calls,
            s.method_misses, s.intrinsic_calls, s.partial_compiled, s.partial_entries,
            s.partial_returns, s.partial_exits, s.string_ops, s.nested_reads,
            s.string_inlined_calls, s.nested_inlined_calls, s.hot_path_exits, s.hot_path_skips,
            s.compile_attempts, s.budget_skips, s.cache_evictions, s.mapped_bytes,
            s.peak_mapped_bytes, s.object_sites, s.objects_created, s.slice_sites,
            s.slices_created, s.runtime_calls, s.runtime_errors, s.deep_inline_sites,
            s.virtual_argument_sites, s.elided_allocations, s.baseline_compiled,
            s.baseline_entries, s.baseline_bytes);
}

static JSValue js_gc(JSContext *ctx, JSValueConst this_val,
                     int argc, JSValueConst *argv)
{
    JS_RunGC(JS_GetRuntime(ctx));
    return JS_UNDEFINED;
}

static JSValue js_navigator_get_userAgent(JSContext *ctx, JSValueConst this_val)
{
    char version[32];
    snprintf(version, sizeof(version), "quickjs-ng/%s", JS_GetVersion());
    return JS_NewString(ctx, version);
}

static const JSCFunctionListEntry navigator_proto_funcs[] = {
    JS_CGETSET_DEF2("userAgent", js_navigator_get_userAgent, NULL, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "Navigator", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry global_obj[] = {
    JS_CFUNC_DEF("gc", 0, js_gc),
};

/* also used to initialize the worker context */
static JSContext *JS_NewCustomContext(JSRuntime *rt)
{
    JSContext *ctx;
    ctx = JS_NewContext(rt);
    if (!ctx)
        return NULL;
    /* system modules */
    js_init_module_std(ctx, "qjs:std");
    js_init_module_os(ctx, "qjs:os");
    js_init_module_bjson(ctx, "qjs:bjson");

    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyFunctionList(ctx, global, global_obj, countof(global_obj));
    JSValue args = JS_NewArray(ctx);
    int i;
    for(i = 0; i < qjs__argc; i++) {
        JS_SetPropertyUint32(ctx, args, i, JS_NewString(ctx, qjs__argv[i]));
    }
    JS_SetPropertyStr(ctx, global, "execArgv", args);
    JS_SetPropertyStr(ctx, global, "argv0", JS_NewString(ctx, qjs__argv[0]));
    JSValue navigator_proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, navigator_proto, navigator_proto_funcs, countof(navigator_proto_funcs));
    JSValue navigator = JS_NewObjectProto(ctx, navigator_proto);
    JS_DefinePropertyValueStr(ctx, global, "navigator", navigator, JS_PROP_CONFIGURABLE | JS_PROP_ENUMERABLE);
    JS_FreeValue(ctx, global);
    JS_FreeValue(ctx, navigator_proto);

    return ctx;
}

struct trace_malloc_data {
    uint8_t *base;
};

static inline unsigned long long js_trace_malloc_ptr_offset(uint8_t *ptr,
                                                struct trace_malloc_data *dp)
{
    return ptr - dp->base;
}

static void JS_PRINTF_FORMAT_ATTR(2, 3) js_trace_malloc_printf(void *opaque, JS_PRINTF_FORMAT const char *fmt, ...)
{
    va_list ap;
    int c;

    va_start(ap, fmt);
    while ((c = *fmt++) != '\0') {
        if (c == '%') {
            /* only handle %p and %zd */
            if (*fmt == 'p') {
                uint8_t *ptr = va_arg(ap, void *);
                if (ptr == NULL) {
                    printf("NULL");
                } else {
                    printf("H%+06lld.%zd",
                           js_trace_malloc_ptr_offset(ptr, opaque),
                           js__malloc_usable_size(ptr));
                }
                fmt++;
                continue;
            }
            if (fmt[0] == 'z' && fmt[1] == 'd') {
                size_t sz = va_arg(ap, size_t);
                printf("%zd", sz);
                fmt += 2;
                continue;
            }
        }
        putc(c, stdout);
    }
    va_end(ap);
}

static void js_trace_malloc_init(struct trace_malloc_data *s)
{
    free(s->base = malloc(8));
}

static void *js_trace_calloc(void *opaque, size_t count, size_t size)
{
    void *ptr;
    ptr = calloc(count, size);
    js_trace_malloc_printf(opaque, "C %zd %zd -> %p\n", count, size, ptr);
    return ptr;
}

static void *js_trace_malloc(void *opaque, size_t size)
{
    void *ptr;
    ptr = malloc(size);
    js_trace_malloc_printf(opaque, "A %zd -> %p\n", size, ptr);
    return ptr;
}

static void js_trace_free(void *opaque, void *ptr)
{
    if (!ptr)
        return;
    js_trace_malloc_printf(opaque, "F %p\n", ptr);
    free(ptr);
}

static void *js_trace_realloc(void *opaque, void *ptr, size_t size)
{
    js_trace_malloc_printf(opaque, "R %zd %p", size, ptr);
    ptr = realloc(ptr, size);
    js_trace_malloc_printf(opaque, " -> %p\n", ptr);
    return ptr;
}

static const JSMallocFunctions trace_mf = {
    js_trace_calloc,
    js_trace_malloc,
    js_trace_free,
    js_trace_realloc,
    js__malloc_usable_size
};

#ifdef QJS_USE_MIMALLOC
static void *js_mi_calloc(void *opaque, size_t count, size_t size)
{
    return mi_calloc(count, size);
}

static void *js_mi_malloc(void *opaque, size_t size)
{
    return mi_malloc(size);
}

static void js_mi_free(void *opaque, void *ptr)
{
    if (!ptr)
        return;
    mi_free(ptr);
}

static void *js_mi_realloc(void *opaque, void *ptr, size_t size)
{
    return mi_realloc(ptr, size);
}

static const JSMallocFunctions mi_mf = {
    js_mi_calloc,
    js_mi_malloc,
    js_mi_free,
    js_mi_realloc,
    mi_usable_size
};
#endif

#define PROG_NAME "qjs"

void help(int exit_status)
{
    printf("QuickJS-ng version %s\n"
           "usage: " PROG_NAME " [options] [file | - [args]]\n"
           "-h  --help         list options\n"
           "-v  --version      print version string and then exit\n"
           "-e  --eval EXPR    evaluate EXPR\n"
           "-i  --interactive  go to interactive mode\n"
           "-C  --script       load as JS classic script (default=autodetect)\n"
           "-m  --module       load as ES module (default=autodetect)\n"
           "-I  --include file include an additional file\n"
           "    --std          make 'std', 'os' and 'bjson' available to script\n"
           "-T  --trace        trace memory allocation\n"
           "-d  --dump         dump the memory usage stats\n"
           "-D  --dump-flags   flags for dumping debug data (see DUMP_* defines)\n",
           JS_GetVersion());
    if (!emscripten_or_wasi)
        printf("-c  --compile FILE compile the given JS file as a standalone executable\n"
               "-o  --out FILE     output file for standalone executables\n"
               "    --exe          select the executable to use as the base, defaults to the current one\n");
    printf("    --memory-limit n       limit the memory usage to 'n' Kbytes\n"
           "    --stack-size n         limit the stack size to 'n' Kbytes\n"
           "    --jit=off|profile|on   select the TinyJIT mode\n"
           "    --jit-threshold=N      set the call and loop backedge thresholds\n"
           "    --jit-cache-size=N     bound executable pages in bytes (0 clears and disables)\n"
           "    --jit-compile-budget=N cap compilation attempts for this runtime\n"
           "    --jit-stats            print JIT statistics to stderr as JSON\n"
           "-q  --quit         just instantiate the interpreter and quit\n");
    exit(exit_status);
}

int main(int argc, char **argv)
{
    JSRuntime *rt;
    JSContext *ctx;
    struct trace_malloc_data trace_data = { NULL };
    int r = 0;
    int optind = 1;
    JSValue ret = JS_UNDEFINED;
    char exebuf[JS__PATH_MAX];
    size_t exebuf_size = sizeof(exebuf);
    char *compile_file = NULL;
    char *exe = NULL;
    char *out = NULL;
    int standalone = 0;
    char *expr = NULL;
    char *dump_flags_str = NULL;
    int interactive = 0;
    int dump_memory = 0;
    int dump_flags = 0;
    int trace_memory = 0;
    int empty_run = 0;
    int module = -1;
    int load_std = 0;
    char *include_list[32];
    int i, include_count = 0;
    int64_t memory_limit = -1;
    int64_t stack_size = -1;
    const char *jit_mode_arg = NULL;
    JSJITMode jit_mode = JS_JIT_OFF;
    uint32_t jit_threshold = 0, jit_cache = 0, jit_budget = UINT32_MAX;
    bool set_cache = false;
    bool jit_stats = false;

    /* save for later */
    qjs__argc = argc;
    qjs__argv = argv;

    /* check if this is a standalone executable */
    if (!emscripten_or_wasi &&
            !js_exepath(exebuf, &exebuf_size) && is_standalone(exebuf)) {
        standalone = 1;
        goto start;
    }

    dump_flags_str = getenv("QJS_DUMP_FLAGS");
    dump_flags = dump_flags_str ? strtol(dump_flags_str, NULL, 16) : 0;

    /* cannot use getopt because we want to pass the command line to
       the script */
    while (optind < argc && *argv[optind] == '-') {
        char *arg = argv[optind] + 1;
        char *longopt = "";
        char *optarg = NULL;
        /* a single - is not an option, it also stops argument scanning */
        if (!*arg)
            break;
        optind++;
        if (*arg == '-') {
            longopt = arg + 1;
            optarg = strchr(longopt, '=');
            if (optarg)
                *optarg++ = '\0';
            arg += strlen(arg);
            /* -- stops argument scanning */
            if (!*longopt)
                break;
        }
        for (; *arg || *longopt; longopt = "") {
            char opt = *arg;
            if (opt) {
                arg++;
                if (!optarg && *arg)
                    optarg = arg;
            }
            if (opt == 'h' || opt == '?' || !strcmp(longopt, "help")) {
                help(0);
            }
            if (opt == 'v' || !strcmp(longopt, "version")) {
                printf("%s\n",JS_GetVersion());
                return 0;
            }
            if (opt == 'e' || !strcmp(longopt, "eval")) {
                if (!optarg) {
                    if (optind >= argc) {
                        fprintf(stderr, "qjs: missing expression for -e\n");
                        exit(1);
                    }
                    optarg = argv[optind++];
                }
                expr = optarg;
                break;
            }
            if (opt == 'I' || !strcmp(longopt, "include")) {
                if (optind >= argc) {
                    fprintf(stderr, "expecting filename");
                    exit(1);
                }
                if (include_count >= countof(include_list)) {
                    fprintf(stderr, "too many included files");
                    exit(1);
                }
                include_list[include_count++] = argv[optind++];
                continue;
            }
            if (opt == 'i' || !strcmp(longopt, "interactive")) {
                interactive++;
                continue;
            }
            if (opt == 'm' || !strcmp(longopt, "module")) {
                module = 1;
                continue;
            }
            if (opt == 'C' || !strcmp(longopt, "script")) {
                module = 0;
                continue;
            }
            if (opt == 'd' || !strcmp(longopt, "dump")) {
                dump_memory++;
                continue;
            }
            if (opt == 'D' || !strcmp(longopt, "dump-flags")) {
                dump_flags = optarg ? strtol(optarg, NULL, 16) : 0;
                break;
            }
            if (opt == 'T' || !strcmp(longopt, "trace")) {
                trace_memory++;
                continue;
            }
            if (!strcmp(longopt, "std")) {
                load_std = 1;
                continue;
            }
            if (opt == 'q' || !strcmp(longopt, "quit")) {
                empty_run++;
                continue;
            }
            if (!strcmp(longopt, "jit") || !strcmp(longopt, "jit-threshold") ||
                !strcmp(longopt, "jit-cache-size") || !strcmp(longopt, "jit-compile-budget")) {
                bool is_mode = !strcmp(longopt, "jit");
                bool cache = !strcmp(longopt, "jit-cache-size");
                bool budget = !strcmp(longopt, "jit-compile-budget");
                if (optarg) {
                    /* Keep the full option in execArgv. */
                    optarg[-1] = '=';
                } else if (optind < argc) {
                    optarg = argv[optind++];
                }
                if (is_mode) {
                    if (optarg && !strcmp(optarg, "off"))
                        jit_mode = JS_JIT_OFF;
                    else if (optarg && !strcmp(optarg, "profile"))
                        jit_mode = JS_JIT_PROFILE;
                    else if (optarg && !strcmp(optarg, "on"))
                        jit_mode = JS_JIT_ON;
                    else {
                        fprintf(stderr, "qjs: --jit expects off, profile or on\n");
                        return 1;
                    }
                    jit_mode_arg = optarg;
                } else if (cache || budget) {
                    if (!parse_jit_number(optarg, cache ? &jit_cache : &jit_budget)) {
                        fprintf(stderr, "qjs: expected an unsigned 32-bit JIT limit\n");
                        return 1;
                    }
                    set_cache |= cache;
                } else {
                    if (!parse_jit_number(optarg, &jit_threshold) || !jit_threshold) {
                        fprintf(stderr, "qjs: --jit-threshold expects an integer from 1 to %" PRIu32 "\n",
                                UINT32_MAX);
                        return 1;
                    }
                }
                break;
            }
            if (!strcmp(longopt, "jit-stats")) {
                if (optarg) {
                    fprintf(stderr, "qjs: --jit-stats takes no argument\n");
                    return 1;
                }
                jit_stats = true;
                break;
            }
            if (!strcmp(longopt, "memory-limit")) {
                if (!optarg) {
                    if (optind >= argc) {
                        fprintf(stderr, "expecting memory limit");
                        exit(1);
                    }
                    optarg = argv[optind++];
                }
                memory_limit = parse_limit(optarg);
                break;
            }
            if (!strcmp(longopt, "stack-size")) {
                if (!optarg) {
                    if (optind >= argc) {
                        fprintf(stderr, "expecting stack size");
                        exit(1);
                    }
                    optarg = argv[optind++];
                }
                stack_size = parse_limit(optarg);
                break;
            }
            if (!emscripten_or_wasi &&
                    (opt == 'c' || !strcmp(longopt, "compile"))) {
                if (!optarg) {
                    if (optind >= argc) {
                        fprintf(stderr, "qjs: missing file for -c\n");
                        exit(1);
                    }
                    optarg = argv[optind++];
                }
                compile_file = optarg;
                break;
            }
            if (!emscripten_or_wasi && (opt == 'o' || !strcmp(longopt, "out"))) {
                if (!optarg) {
                    if (optind >= argc) {
                        fprintf(stderr, "qjs: missing file for -o\n");
                        exit(1);
                    }
                    optarg = argv[optind++];
                }
                out = optarg;
                break;
            }
            if (!emscripten_or_wasi && !strcmp(longopt, "exe")) {
                if (!optarg) {
                    if (optind >= argc) {
                        fprintf(stderr, "qjs: missing file for --exe\n");
                        exit(1);
                    }
                    optarg = argv[optind++];
                }
                exe = optarg;
                break;
            }
            if (opt) {
                fprintf(stderr, "qjs: unknown option '-%c'\n", opt);
            } else {
                fprintf(stderr, "qjs: unknown option '--%s'\n", longopt);
            }
            help(1);
        }
    }

    if (!emscripten_or_wasi && compile_file && !out)
        help(1);

start:

    if (trace_memory) {
        js_trace_malloc_init(&trace_data);
        rt = JS_NewRuntime2(&trace_mf, &trace_data);
    } else {
#ifdef QJS_USE_MIMALLOC
        rt = JS_NewRuntime2(&mi_mf, NULL);
#else
        rt = JS_NewRuntime();
#endif
    }
    if (!rt) {
        fprintf(stderr, "qjs: cannot allocate JS runtime\n");
        exit(2);
    }
    if (memory_limit >= 0)
        JS_SetMemoryLimit(rt, (size_t)memory_limit);
    if (stack_size >= 0)
        JS_SetMaxStackSize(rt, (size_t)stack_size);
    if (dump_flags != 0)
        JS_SetDumpFlags(rt, dump_flags);
    if (jit_mode_arg && !JS_SetJITMode(rt, jit_mode)) {
        fprintf(stderr, "qjs: --jit=%s is unavailable in this build\n", jit_mode_arg);
        JS_FreeRuntime(rt);
        return 1;
    }
    if (jit_threshold)
        JS_SetJITThreshold(rt, jit_threshold);
    if (set_cache)
        JS_SetJITCacheLimit(rt, jit_cache);
    if (jit_budget != UINT32_MAX)
        JS_SetJITCompileBudget(rt, jit_budget);
    js_std_set_worker_new_context_func(JS_NewCustomContext);
    js_std_init_handlers(rt);
    ctx = JS_NewCustomContext(rt);
    if (!ctx) {
        fprintf(stderr, "qjs: cannot allocate JS context\n");
        exit(2);
    }

    /* loader for ES6 modules */
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    JS_SetDynamicImportFunc(rt, js_dynamic_import, NULL);

    /* exit on unhandled promise rejections */
    JS_SetHostPromiseRejectionTracker(rt, js_std_promise_rejection_tracker, NULL);

    if (!empty_run) {
        js_std_add_helpers(ctx, argc - optind, argv + optind);

        /* make 'std' and 'os' visible to non module code */
        if (load_std) {
            const char *str =
                "import * as bjson from 'qjs:bjson';\n"
                "import * as std from 'qjs:std';\n"
                "import * as os from 'qjs:os';\n"
                "globalThis.bjson = bjson;\n"
                "globalThis.std = std;\n"
                "globalThis.os = os;\n";
            eval_buf(ctx, str, strlen(str), "<input>", JS_EVAL_TYPE_MODULE);
        }

        for(i = 0; i < include_count; i++) {
            if (eval_file(ctx, include_list[i], 0))
                goto fail;
        }

        if (standalone) {
            JSValue ns = load_standalone_module(ctx);
            if (JS_IsException(ns))
                goto fail;
            JSValue func = JS_GetPropertyStr(ctx, ns, "runStandalone");
            JS_FreeValue(ctx, ns);
            if (JS_IsException(func))
                goto fail;
            ret = JS_Call(ctx, func, JS_UNDEFINED, 0, NULL);
            JS_FreeValue(ctx, func);
        } else if (compile_file) {
            JSValue ns = load_standalone_module(ctx);
            if (JS_IsException(ns))
                goto fail;
            JSValue func = JS_GetPropertyStr(ctx, ns, "compileStandalone");
            JS_FreeValue(ctx, ns);
            if (JS_IsException(func))
                goto fail;
            JSValue args[3];
            args[0] = JS_NewString(ctx, compile_file);
            args[1] = JS_NewString(ctx, out);
            args[2] = exe != NULL ? JS_NewString(ctx, exe) : JS_UNDEFINED;
            ret = JS_Call(ctx, func, JS_UNDEFINED, 3, (JSValueConst *)args);
            JS_FreeValue(ctx, func);
            JS_FreeValue(ctx, args[0]);
            JS_FreeValue(ctx, args[1]);
            JS_FreeValue(ctx, args[2]);
        } else if (expr) {
            int flags = module ? JS_EVAL_TYPE_MODULE : 0;
            if (eval_buf(ctx, expr, strlen(expr), "<cmdline>", flags))
                goto fail;
        } else if (optind >= argc) {
            /* interactive mode */
            interactive = 1;
        } else {
            const char *filename = argv[optind];
            if (!strcmp(filename, "-")) {
                if (eval_stream(ctx, "<stdin>", stdin, module))
                    goto fail;
            } else {
                if (eval_file(ctx, filename, module))
                    goto fail;
            }
        }
        if (interactive) {
            JS_SetHostPromiseRejectionTracker(rt, NULL, NULL);
            js_std_eval_binary(ctx, qjsc_repl, qjsc_repl_size, 0);
        }
        if (standalone || compile_file) {
            if (JS_IsException(ret)) {
                r = 1;
            } else {
                JS_FreeValue(ctx, ret);
                r = js_std_loop(ctx);
            }
        } else {
            r = js_std_loop(ctx);
        }
        if (r) {
            js_std_dump_error(ctx);
            goto fail;
        }
    }

    if (dump_memory) {
        JSMemoryUsage stats;
        JS_ComputeMemoryUsage(rt, &stats);
        JS_DumpMemoryUsage(stdout, &stats, rt);
    }
    if (jit_stats)
        dump_jit_stats(rt);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);

    if (empty_run && dump_memory) {
        clock_t t[5];
        double best[5] = {0};
        int i, j;
        for (i = 0; i < 100; i++) {
            t[0] = clock();
            rt = JS_NewRuntime();
            t[1] = clock();
            ctx = JS_NewContext(rt);
            t[2] = clock();
            JS_FreeContext(ctx);
            t[3] = clock();
            JS_FreeRuntime(rt);
            t[4] = clock();
            for (j = 4; j > 0; j--) {
                double ms = 1000.0 * (t[j] - t[j - 1]) / CLOCKS_PER_SEC;
                if (i == 0 || best[j] > ms)
                    best[j] = ms;
            }
        }
        printf("\nInstantiation times (ms): %.3f = %.3f+%.3f+%.3f+%.3f\n",
               best[1] + best[2] + best[3] + best[4],
               best[1], best[2], best[3], best[4]);
    }
    return 0;
 fail:
    if (jit_stats)
        dump_jit_stats(rt);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return 1;
}

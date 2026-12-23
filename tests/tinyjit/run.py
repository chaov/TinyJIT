"""Compare the three modes of a JIT-enabled qjs. Add --bench for timings."""
import argparse
from collections import Counter
import json
import os
from pathlib import Path
import random
from statistics import median
import subprocess
import time


SCRIPT = Path(__file__).resolve().with_name("loops.js")
MODES = ("off", "profile", "on")
NATIVE = ("compiled", "entries", "iterations", "code_bytes")
CALL_FIELDS = ("direct_sites", "inline_sites", "direct_calls", "inlined_calls",
               "call_misses", "call_exits", "unboxed_args", "unboxed_returns",
               "block_inline_sites", "block_inlined_calls", "object_calls", "method_calls",
               "method_misses", "intrinsic_calls")
REGION_FIELDS = ("partial_compiled", "partial_entries", "partial_returns", "partial_exits",
                 "string_ops", "nested_reads")
INLINE_FIELDS = ("string_inlined_calls", "nested_inlined_calls", "hot_path_exits", "hot_path_skips")
RUNTIME_FIELDS = ("compile_attempts", "budget_skips", "cache_evictions", "mapped_bytes",
                  "peak_mapped_bytes", "object_sites", "objects_created", "slice_sites",
                  "slices_created", "runtime_calls", "runtime_errors", "deep_inline_sites",
                  "virtual_argument_sites", "elided_allocations")
FIELDS = (*NATIVE, *CALL_FIELDS, *REGION_FIELDS, *INLINE_FIELDS, *RUNTIME_FIELDS,
          "calls", "backedges", "overflows", "guard_misses",
          "interrupts", "unsupported", "float_loops", "array_loops", "array_exits",
          "typed_loops", "typed_exits", "shape_loops", "shape_misses",
          "function_compiled", "function_entries", "function_returns", "function_exits",
          "function_skips", "shape_extensions", "store_loops")
FLOATS = ("typeRecovery", "floatMath", "floatPhi", "mixedPhi", "floatCmp",
          "floatTruth", "floatSpill", "floatScale", "floatDiv", "floatNeg", "widen")
ARRAYS = ("access", "dense", "lengthSum", "arrayOob", "arrayEffects", "arraySources",
          "arrayWrite", "arrayCopy", "arrayAlias", "arrayFrozen", "arrayCompound", "transform",
          "normalize")
INT_VIEWS = ("Int8", "Uint8", "Int16", "Uint16", "Int32", "Uint32")
VIEWS = (*INT_VIEWS, "Uint8Clamped", "Float32", "Float64")
TYPED = ("typedLength", "typedPrototype", "typedResize", "typedAlias", "typedOob",
         "typedNegative", "typedWriteOob", "typedFloat", "typedNonfinite",
         "typedDetached", "typedKinds", "typedClamped", "typedHigh")
TYPED_BENCH = ("i32Read", "f64Read", "f32Scale")
SHAPES = ("field", "point", "shapeLength", "shapeChanges", "shapeEffects", "shapeValues",
          "shapeLayout", "storeLoop")
WRITES = ("entryWrite", "entryAlias", "entryAssign", "entryStore", "entryOverflow", "entryArray",
          "entryMethod")
FUNCTIONS = ("entryMath", "entryBool", "entryBoolExit", "entryRef", "entryLoop",
             "entryNested", "entryGuard", "entryBackoff", "entryRead", *WRITES)
# Successful direct and inlined calls, respectively. At threshold 4 the
# fourth function invocation is native, or the fifth iteration for OSR.
CALLS = {"callInline": (0, 5), "callDirect": (5, 0), "callTail": (0, 5),
         "callLarge": (5, 0), "callArity": (0, 0), "callMixed": (0, 15),
         "callArities": (0, 5), "callBranch": (0, 5), "callPhi": (0, 5),
         "callCaptured": (0, 4), "callGlobal": (0, 3), "callTarget": (0, 3),
         "callInlineExit": (0, 3), "callDirectExit": (3, 0), "callLoop": (0, 96),
         "callAlternate": (0, 249),
         "callSpillInt": (60, 0), "callSpillFloat": (60, 0), "callBranchExit": (0, 3),
         "callObject": (0, 8), "callObjectBranch": (0, 3), "callObjectGuard": (0, 3),
         "callMethodOwn": (0, 4), "callMethodProto": (0, 4), "callMethodExit": (0, 2),
         "callMethodArgExit": (0, 3), "callMethodLoop": (0, 60),
         "callObjectDirect": (5, 0), "callMethodDirect": (3, 0), "callMethodThisDirect": (3, 0)}
# Calls inlined across multiple blocks are already counted in inlined_calls.
BLOCK_CALLS = {"callMixed": 10, "callArities": 3, "callBranch": 5, "callPhi": 5,
               "callCaptured": 4, "callBranchExit": 3, "callObjectBranch": 3,
               "callMethodExit": 2, "callMethodLoop": 60}
INTRINSICS = ("mathIntrinsic", "mathTarget")
DENSE_OBJECTS = ("denseObjects", "densePending")
PARTIAL = ("partialAscii", "partialAlias", "partialWiden", "partialScratch")
STRINGS = ("stringRead", "stringTarget", "stringExit")
NESTED = ("nestedRead", "nestedAlias", "nestedIdentity", "nestedWalk", "nestedStack",
          "nestedNullTail")
REGIONS = (*PARTIAL, *STRINGS, *NESTED, "argCoerce", "argSpread", "argCarry")
INLINE_STRINGS = ("inlineStringLoop", "inlineStringBranch", "inlineStringExit", "inlineStringTarget")
INLINE_NESTED = ("inlineNestedLoop", "inlineNestedGuard")
INLINE_PATHS = (*INLINE_STRINGS, *INLINE_NESTED, "inlineNestedString", "inlineMixedPaths", "inlineOptions",
                "inlineTree", "inlineMethodTree", "inlineGlobalTree", "inlineTreeExit", "inlineTreeOverflow",
                "inlineHotPrefix", "inlineRing", "inlineClosureTDZ", "inlineShallowHelper", "splitBackedges")
INTERPRETED = ("cold", "limits", "tdz", "entryConstructor")
UNSUPPORTED_LOOPS = ("remainder", "typedFallback")


def require(ok, message):
    if not ok:
        raise SystemExit(message)


def check_function(case, stats):
    require(stats["function_compiled"] and stats["function_returns"] >= 2,
            f"{case}: no complete native calls: {stats}")
    if case in ("entryLoop", "entryNested"):
        count = 53 if case == "entryLoop" else 217
        require(stats["iterations"] == count and not stats["backedges"],
                f"{case}: expected all backedges inside the compiled function: {stats}")
    else:
        require(not stats["iterations"] and not stats["backedges"],
                f"{case}: unexpected loop in function test: {stats}")
    if case in WRITES:
        require(stats["store_loops"] and stats["shape_loops"],
                f"{case}: no property store: {stats}")
    if case in ("entryMath", "entryBool", "entryRef", "entryLoop", "entryNested",
                "entryAssign", "entryAlias"):
        require(not stats["function_exits"] and not stats["guard_misses"],
                f"{case}: unexpected fallback: {stats}")
    if case == "entryGuard":
        require(stats["guard_misses"] >= 2, f"{case}: missed argument guard: {stats}")
    if case == "entryBackoff":
        require(stats["function_exits"] == stats["array_exits"] == 9 and
                stats["function_skips"] == 16 + 32 + 16 and stats["function_returns"] == 4,
                f"{case}: unexpected cooldown, retry or reset: {stats}")
    if case in ("entryBoolExit", "entryOverflow", "entryArray"):
        reason = "array_exits" if case == "entryArray" else "overflows"
        require(stats["function_exits"] == stats[reason] == 1,
                f"{case}: missing or repeated side exit: {stats}")
    if case == "entryRead":
        require(stats["function_compiled"] == 1 and stats["shape_extensions"] == 3 and
                stats["shape_misses"] == 1 and stats["function_returns"] >= 9,
                f"{case}: four-layout read cache not reused: {stats}")
    if case == "entryWrite":
        require(stats["function_compiled"] == 1 and stats["shape_extensions"] == 2 and
                not stats["shape_misses"] and stats["function_returns"] >= 6,
                f"{case}: polymorphic write cache not reused: {stats}")
    if case == "entryMethod":
        require(stats["function_returns"] == 3 and stats["shape_extensions"] == 2 and
                stats["overflows"] == 1 and stats["shape_misses"] == 1,
                f"{case}: receiver recovery or guard failure: {stats}")
    if case == "entryStore":
        require(stats["shape_misses"] >= 4, f"{case}: missed store guards: {stats}")


def check_calls(case, stats):
    direct, inline = CALLS[case]
    blocks = BLOCK_CALLS.get(case, 0)
    method = case.startswith("callMethod")
    objects = (case.startswith("callObject") or case == "callAlternate" or
               (method and case not in ("callMethodArgExit", "callMethodThisDirect")))
    argc = {"callGlobal": 0, "callLoop": 1, "callLarge": 4, "callObjectBranch": 0,
            "callMethodExit": 0, "callMethodThisDirect": 2}.get(case, 1 if objects or method else 2)
    args = 8 if case == "callArities" else argc * (direct + inline)
    sites = {"callMixed": 3, "callArities": 2, "callObject": 2,
             "callAlternate": 2}.get(case, int(inline > 0))
    require((stats["direct_calls"], stats["inlined_calls"]) == (direct, inline) and
            stats["direct_sites"] == int(direct > 0) and stats["inline_sites"] == sites and
            stats["block_inlined_calls"] == blocks and
            stats["block_inline_sites"] == (2 if case == "callMixed" else int(blocks > 0)),
            f"{case}: incorrect lowering or successful call count: {stats}")
    require(stats["object_calls"] == (direct + inline if objects else 0) and
            stats["method_calls"] == (direct + inline if method else 0),
            f"{case}: incorrect object or receiver coverage: {stats}")
    require(stats["unboxed_returns"] == direct + inline and
            stats["unboxed_args"] == args and
            stats["function_returns"] >= direct + inline,
            f"{case}: missing unboxed values or native returns: {stats}")
    if case in ("callTarget", "callCaptured", "callGlobal"):
        require(stats["call_misses"], f"{case}: no callee identity miss: {stats}")
    if case in ("callMethodOwn", "callMethodProto"):
        require(stats["method_misses"] >= 2, f"{case}: missing method guard: {stats}")
    if case == "callMethodDirect":
        require(stats["method_misses"] and stats["shape_extensions"],
                f"{case}: missing direct method guard or alternate layout: {stats}")
    if case in ("callObjectGuard", "callObjectDirect"):
        misses = 2 if case == "callObjectGuard" else 1
        require(stats["shape_misses"] >= misses and stats["shape_extensions"],
                f"{case}: missing argument field guard: {stats}")
    if case in ("callObjectDirect", "callMethodDirect", "callMethodThisDirect"):
        require(stats["store_loops"], f"{case}: no native store before direct call: {stats}")
    if case in ("callInlineExit", "callDirectExit", "callBranchExit", "callMethodExit",
                "callMethodDirect"):
        require(stats["call_exits"] == 1 and stats["store_loops"],
                f"{case}: missing call bailout following native store: {stats}")
    else:
        require(not stats["call_exits"], f"{case}: unexpected callee bailout: {stats}")
    if case == "callMethodArgExit":
        require(stats["overflows"] and stats["store_loops"],
                f"{case}: argument overflow was not exercised: {stats}")
    if case in ("callLoop", "callSpillInt", "callSpillFloat", "callMethodLoop"):
        require(stats["iterations"] == direct + inline and stats["backedges"] == 4,
                f"{case}: OSR did not cover remaining calls: {stats}")
    if case == "callAlternate":
        # Four interpreted iterations to warm up, one to reenter on each
        # of three later visits. Include four native outer backedges.
        require(stats["compiled"] - stats["function_compiled"] == 2 and
                not stats["call_misses"] and not stats["shape_misses"] and stats["backedges"] == 7 and
                stats["iterations"] == inline + 4,
                f"{case}: failed to reuse both OSR versions or count outer edges: {stats}")


def check_inline_paths(case, stats):
    if case == "inlineGlobalTree":
        require(stats["iterations"] >= 240 and stats["call_misses"] and
                stats["inlined_calls"] >= 3 * stats["iterations"],
                f"{case}: failed to recheck a nested global binding: {stats}")
        return
    if case == "inlineTree":
        # Three calls along one path plus an independent sibling. All four
        # must commit together on each completed native iteration.
        require(stats["block_inlined_calls"] >= 240 and stats["call_misses"] and
                stats["inlined_calls"] >= 4 * stats["iterations"] >= 960 and
                stats["string_inlined_calls"] >= 720 and stats["nested_inlined_calls"] >= 720,
                f"{case}: missing multi-level captured calls or target guard: {stats}")
        return
    if case == "inlineMethodTree":
        require(stats["method_calls"] >= 112 and stats["call_misses"] and
                stats["inlined_calls"] >= 3 * stats["method_calls"] and stats["float_loops"],
                f"{case}: method's transitive binding was not guarded: {stats}")
        return
    if case in ("inlineTreeExit", "inlineTreeOverflow"):
        require(stats["call_exits"] >= 3 and stats["store_loops"] and
                stats["unboxed_args"] == stats["inlined_calls"] >= 6,
                f"{case}: failed to replay a nested call after the caller store: {stats}")
        if case == "inlineTreeExit":
            require(stats["string_inlined_calls"] >= 3 * stats["iterations"] >= 336,
                    f"{case}: string parameters did not cross the entire chain: {stats}")
        return
    if case == "splitBackedges":
        require(stats["iterations"] == 152 and stats["entries"] == 2 and
                stats["runtime_calls"] == 27 and not stats["call_exits"] and stats["unsupported"],
                f"{case}: callback continue or second hot backedge lost: {stats}")
        return
    if case == "inlineClosureTDZ":
        require(stats["partial_returns"] >= 32 and stats["guard_misses"],
                f"{case}: failed to recheck an uninitialized captured binding: {stats}")
        return
    if case == "inlineShallowHelper":
        require(stats["block_inlined_calls"] == stats["iterations"] >= 120 and
                stats["inlined_calls"] >= 2 * stats["iterations"] and
                not stats["nested_inlined_calls"] and not stats["nested_reads"],
                f"{case}: plain helper access classified as nested or missing: {stats}")
        return
    if case == "inlineRing":
        require(stats["partial_returns"] >= 32 and stats["partial_exits"] and
                stats["block_inlined_calls"] >= stats["iterations"] >= 200 and
                stats["nested_inlined_calls"] >= 400 and stats["nested_reads"] and
                stats["hot_path_exits"] >= 2 and stats["call_misses"],
                f"{case}: missing native walk, helper guard or cold exit: {stats}")
        return
    if case == "inlineHotPrefix":
        # Four consecutive exits before any native backedge should trigger
        # sixteen skipped OSR attempts. The final visit must reuse the code.
        require(stats["hot_path_exits"] == 5 and stats["hot_path_skips"] == 16 and
                stats["iterations"] == stats["block_inlined_calls"] == 18 and
                stats["partial_returns"] >= 37 and stats["store_loops"],
                f"{case}: missing prefix exit, cooldown or recovery: {stats}")
        return
    # Both counters can describe the same call when a callee reads a
    # primitive string through an object path. No successful call is counted twice.
    strings, paths = stats["string_inlined_calls"], stats["nested_inlined_calls"]
    if case not in INLINE_NESTED:
        require(strings >= 2 and stats["string_ops"], f"{case}: no string inlining: {stats}")
    if case not in INLINE_STRINGS:
        require(paths >= 2 and stats["nested_reads"], f"{case}: no path inlining: {stats}")
    if case == "inlineNestedString":
        require(strings == paths == stats["inlined_calls"],
                f"{case}: failed to account for overlapping specializations: {stats}")
    if case in ("inlineStringLoop", "inlineNestedLoop"):
        minimum = 240 if case == "inlineStringLoop" else 176
        require(stats["iterations"] == stats["inlined_calls"] >= minimum and
                stats["compiled"] > stats["function_compiled"],
                f"{case}: loop kept calling through the VM: {stats}")
    if case == "inlineStringBranch":
        require(stats["block_inlined_calls"] == strings,
                f"{case}: missing branch inlining: {stats}")
    if case in ("inlineStringExit", "inlineMixedPaths"):
        count = 2 if case == "inlineStringExit" else 1
        require(stats["call_exits"] >= count and stats["store_loops"],
                f"{case}: no bailout after caller store: {stats}")
    if case in ("inlineStringTarget", "inlineNestedGuard"):
        require(stats["guard_misses"] >= 3, f"{case}: did not revalidate changed paths: {stats}")


def check_region(case, stats):
    if case == "nestedNullTail":
        require(stats["iterations"] == stats["nested_reads"] >= 200 and
                stats["hot_path_skips"] == 32 and stats["shape_misses"],
                f"{case}: missing terminal guard, short walk cooldown or recovery: {stats}")
        return
    if case in ("nestedWalk", "nestedStack"):
        require(stats["iterations"] >= 120 and stats["nested_reads"] >= 120 and
                stats["compiled"] > stats["function_compiled"],
                f"{case}: missing OSR object traversal: {stats}")
        return
    require(stats["function_returns"] >= 2, f"{case}: no sustained native execution: {stats}")
    if case in PARTIAL:
        require(stats["partial_compiled"] and stats["partial_returns"] >= 2 and
                stats["partial_exits"], f"{case}: missing partial return or exit: {stats}")
    if case == "partialWiden":
        require(not stats["guard_misses"] and not stats["nested_reads"],
                f"{case}: retained an unreachable nested field: {stats}")
    if case == "partialScratch":
        require(stats["iterations"] >= 7 and stats["partial_exits"] >= 3 and stats["string_ops"],
                f"{case}: missing native loop or previous integer recovery: {stats}")
    if case in STRINGS:
        require(stats["string_ops"] >= 2, f"{case}: no native string operations: {stats}")
    if case == "stringRead":
        require(stats["function_returns"] >= 5 and stats["function_exits"],
                f"{case}: missing UTF-16 reads or out-of-bounds exit: {stats}")
    if case == "stringTarget":
        require(stats["guard_misses"] >= 3, f"{case}: stale string method target: {stats}")
    if case == "stringExit":
        require(stats["overflows"] == 1 and stats["store_loops"],
                f"{case}: missing overflow after a property store: {stats}")
    if case in NESTED or case == "partialAlias":
        require(stats["nested_reads"] >= 2, f"{case}: missing nested field reads: {stats}")
    if case == "nestedRead":
        require(stats["guard_misses"] >= 4, f"{case}: missing object guards: {stats}")
    if case in ("nestedAlias", "partialAlias"):
        require(stats["store_loops"], f"{case}: missing property stores: {stats}")
    if case == "argCoerce":
        require(stats["store_loops"] and stats["function_exits"] == stats["overflows"] == 6,
                f"{case}: missing conversion exits after stores: {stats}")
    if case == "argSpread":
        require(stats["function_compiled"] == stats["float_loops"] == 2 and
                not stats["function_exits"], f"{case}: missing parameter assignment: {stats}")
    if case == "argCarry":
        require(stats["iterations"] == 77 and stats["overflows"] == 1,
                f"{case}: missing loop-carried parameter or overflow: {stats}")


def run(qjs, mode, case, *args):
    cmd = [qjs]
    if mode != "base":
        cmd.extend(["--jit=" + mode, "--jit-stats"])
        if "bench" not in args:
            # Exercise these OSR sites without also compiling their enclosing function.
            threshold = 8 if case in ("widen", "widenMask", "widenXor", "failedWiden", "shapeLayout",
                                      "inlineRing", "nestedNullTail") else 4
            cmd.append(f"--jit-threshold={threshold}")
    if case == "normalize":
        cmd.append(SCRIPT.with_name("normalize.js"))
    else:
        cmd.extend([SCRIPT, case, *args])
    result = subprocess.run(cmd, text=True, capture_output=True, timeout=30)
    tag = f"{case} {' '.join(args)} ({mode})"
    require(result.returncode == 0, f"{tag}: {result.stderr}{result.stdout}")
    if mode == "base":
        return result.stdout.strip(), {"code_bytes": 0}
    lines = [line[4:] for line in result.stderr.splitlines() if line.startswith("JIT {")]
    require(len(lines) == 1, f"{tag}: missing or duplicate statistics: {result.stderr}")
    stats = json.loads(lines[0])
    require(all(type(stats.get(k)) is int and stats[k] >= 0 for k in FIELDS),
            f"{tag}: invalid statistics: {stats}")
    nested = stats["direct_calls"] + stats["inlined_calls"]
    require(stats["block_inlined_calls"] <= stats["inlined_calls"] and
            max(stats["string_inlined_calls"], stats["nested_inlined_calls"]) <= stats["inlined_calls"] and
            stats["block_inline_sites"] <= stats["inline_sites"] and
            stats["method_calls"] <= nested and stats["object_calls"] <= nested and
            stats["method_misses"] <= stats["call_misses"] and nested <= stats["function_returns"],
            f"{tag}: inconsistent call statistics: {stats}")
    require(stats["function_compiled"] <= stats["compiled"] and
            stats["function_returns"] + stats["function_exits"] == stats["function_entries"] and
            stats["function_entries"] <= stats["entries"] and
            stats["function_entries"] + stats["function_skips"] <= stats["calls"],
            f"{tag}: inconsistent function statistics: {stats}")
    require(stats["partial_compiled"] <= stats["function_compiled"] and
            stats["partial_returns"] + stats["partial_exits"] == stats["partial_entries"] and
            stats["partial_returns"] <= stats["function_returns"] and
            stats["partial_exits"] <= stats["function_exits"],
            f"{tag}: inconsistent partial function statistics: {stats}")
    if mode != "on" or case in INTERPRETED:
        require(not any(stats[k] for k in (*NATIVE, *CALL_FIELDS, *REGION_FIELDS, *INLINE_FIELDS)),
                f"{tag}: unexpected JIT code: {stats}")
        if mode == "on" and case == "limits":
            require(stats["unsupported"] >= 2, f"{tag}: limits not exercised: {stats}")
    elif case in UNSUPPORTED_LOOPS:
        # An entry prefix can reach a return on the zero-trip path. All of
        # these calls actually reach the unsupported operation in the body.
        require(stats["compiled"] == stats["partial_compiled"] and
                stats["entries"] == stats["partial_exits"] and
                not stats["iterations"] and not stats["typed_loops"],
                f"{tag}: executed an unsupported loop: {stats}")
    elif case == "fallback":
        # The callback writes a capture on every invocation. The caller
        # can now stay native, but neither the getter nor the call can fuse.
        require(stats["iterations"] == stats["runtime_calls"] == 96 and
                not stats["shape_loops"] and not stats["inline_sites"] and
                not stats["direct_sites"] and not stats["call_exits"] and
                stats["compiled"] == stats["function_compiled"] + 1,
                f"{tag}: lost callback boundary: {stats}")
    elif case == "shapeFallback":
        # A constant getter may compile on its own.
        require(not stats["iterations"] and not stats["shape_loops"] and
                not stats["direct_sites"] and not stats["inline_sites"] and
                stats["compiled"] == stats["function_compiled"],
                f"{tag}: unexpected native caller loop: {stats}")
    elif case in CALLS:
        check_calls(case, stats)
    elif case in INLINE_PATHS:
        check_inline_paths(case, stats)
    elif case in REGIONS:
        check_region(case, stats)
    elif case in INTRINSICS:
        expected = 5 + (1 + 1 + 3) * 8 if case == "mathIntrinsic" else 3
        require(stats["intrinsic_calls"] == expected and not nested,
                f"{case}: expected {expected} intrinsic calls: {stats}")
        if case == "mathTarget":
            require(stats["method_misses"] >= 2, f"{case}: stale intrinsic target: {stats}")
    elif case == "numberType":
        require(stats["function_returns"] >= 5 and stats["guard_misses"] >= 4,
                f"{case}: missing numeric typeof specialization or fallback: {stats}")
    elif case == "permutation":
        require(stats["array_loops"] == 3 and stats["function_returns"] == 3 and
                stats["array_exits"] == 3,
                f"{case}: unexpected native swaps or fallback count: {stats}")
    elif case in DENSE_OBJECTS:
        exits = 4 if case == "denseObjects" else 1
        require(stats["array_exits"] == exits and stats["shape_loops"] and
                stats["iterations"] == stats["object_calls"] == stats["inlined_calls"] and
                stats["iterations"] >= (300 if case == "denseObjects" else 27) and
                not stats["unboxed_args"], f"{case}: missing object array guards: {stats}")
    elif case in FUNCTIONS:
        check_function(case, stats)
    else:
        require(all(stats[k] for k in NATIVE), f"{tag}: no native execution: {stats}")
        if case.startswith("exit"):
            require(stats["overflows"] > 0, f"{tag}: missed overflow: {stats}")
        if case == "guards":
            require(stats["guard_misses"] > 0, f"{tag}: no guard miss: {stats}")
        if case == "pair":
            require(stats["compiled"] >= 2, f"{tag}: second loop missing: {stats}")
        if case in ("widen", "widenMask", "widenXor"):
            require(stats["compiled"] == 2 and stats["entries"] == 4 and
                    stats["guard_misses"] == 2, f"{tag}: failed to widen: {stats}")
        if case == "failedWiden":
            require(stats["compiled"] == 1 and stats["entries"] == 2 and
                    stats["unsupported"] == 1, f"{tag}: repeated/invalid widening: {stats}")
        if case in FLOATS:
            require(stats["float_loops"] > 0, f"{tag}: no float loop: {stats}")
        if case in ARRAYS:
            require(stats["array_loops"] > 0, f"{tag}: no array loop: {stats}")
        if case.startswith("typed") or case in TYPED_BENCH:
            require(stats["typed_loops"] > 0 and stats["array_loops"] == 0,
                    f"{tag}: no dedicated typed array loop: {stats}")
        if case in ("typedRead", "typedWrite", "typedCast"):
            require(stats["iterations"] >= 40 and not stats["typed_exits"],
                    f"{tag}: short typed array path: {stats}")
        if case in ("typedClamped", "typedHigh", "typedFloat"):
            require(not stats["typed_exits"], f"{tag}: unexpected conversion exit: {stats}")
        if case in ("typedOob", "typedNegative", "typedWriteOob", "typedNonfinite"):
            require(stats["typed_exits"] > 0, f"{tag}: missed typed exit: {stats}")
        if case in SHAPES:
            require(stats["shape_loops"] > 0, f"{tag}: no own property loop: {stats}")
        if case in ("shapeChanges", "shapeEffects", "shapeValues"):
            require(stats["shape_misses"] > 0, f"{tag}: missing property guard: {stats}")
        if case == "shapeLayout":
            require(stats["shape_extensions"] == 2 and not stats["shape_misses"],
                    f"{tag}: missing polymorphic OSR guards: {stats}")
        if case == "storeLoop":
            require(stats["store_loops"] and stats["iterations"] >= 16 and not stats["shape_misses"],
                    f"{tag}: missed aliased property stores: {stats}")
        if "bench" in args:
            require(not any(stats[k] for k in ("array_exits", "typed_exits", "shape_misses", "overflows")),
                    f"{tag}: unexpected side exit in benchmark: {stats}")
        elif case in ("arrayOob", "arrayEffects", "arrayWrite", "arrayCopy", "transform"):
            require(stats["array_exits"] > 0, f"{tag}: missed array exit: {stats}")
        if case in ("dense", "lengthSum"):
            require(stats["iterations"] >= 1000, f"{tag}: short array path: {stats}")
        if case == "normalize":
            # The Array.from callback is an additional floating-point function.
            require(stats["array_loops"] == 3 and stats["float_loops"] == 4 and
                    stats["function_compiled"] == 1 and stats["function_returns"] > 250000 and
                    stats["iterations"] > 750000 and stats["array_exits"] == 0,
                    f"{tag}: missing normalization loops: {stats}")
    if mode == "off":
        require(not stats["calls"] and not stats["backedges"], f"{tag}: {stats}")
    if mode == "profile" and case == "sum":
        require(stats["calls"] > 0 and stats["backedges"] > 0 and
                0 < stats["int_samples"] <= stats["feedback_samples"] and
                0 < stats["branches_taken"] <= stats["branches"], f"{tag}: {stats}")
    return result.stdout.strip(), stats


def check(qjs):
    names = ("cold", "sum", "letAdd", "letSub", "countdown", "doWhile", "pair",
             "merge", "stackPhi", "deadPhi",
             "swap", "sparse", "spills", "wide", "bits", "exitAdd", "exitSub", "exitInc", "exitDec",
             "exitDeep", "exitMul", "exitUnsigned", "guards", *FLOATS, *ARRAYS, *SHAPES,
             *TYPED, "typedFallback", "shapeFallback", "limits", "remainder", "fallback",
             "widenMask", "widenXor", "failedWiden", "tdz", *FUNCTIONS, "entryConstructor", *CALLS, *INTRINSICS,
             "numberType", "permutation", *DENSE_OBJECTS, *REGIONS, *INLINE_PATHS)
    cases = [(name,) for name in names]
    # Each element kind gets its own process, code cache and execution counters.
    cases.extend((case, view) for view in VIEWS for case in ("typedRead", "typedWrite"))
    cases.extend(("typedCast", view) for view in INT_VIEWS)
    rng = random.Random(2026)
    cases.extend(("slots", "".join(rng.sample("0123456", 7))) for _ in range(12))
    expected = {"cold": "3", "wide": "486400001", "sparse": "130808", "slots": "14276 19148",
                "limits": "170000000 69", "typeRecovery": "435.5 436.5 437.5 440",
                "floatCmp": "3232\n2944\n3392\n1024\n3232\n3392\n1184",
                "floatTruth": "96 128 128 96",
                "widen": "440 435.5 436.5 437.5 444", "arrayCompound": "10.5 20.5 -109 -89",
                "tdz": "ReferenceError", "failedWiden": "80 NaN NaN NaN 120",
                "widenXor": "100 0 20 40 148",
                "widenMask": "100 0 20 40 148",
                "transform": "255000.25 -0.5 -7.5\n254948 6.5 -2 0.5",
                "arrayWrite": "780 40 18.25 39.25", "arrayCopy": "true NaN Infinity copy 39.5",
                "dense": "523776\n523756.25\nNaN", "lengthSum": "72009000\n603.5",
                "arrayOob": "NaN", "arraySources": "300\n300 49\n300 0123456789\nNaN\n307 1\n300",
                "typedOob": "NaN,496", "typedNegative": "NaN", "typedWriteOob": "780 40 29.25\n780 2 2",
                "typedDetached": "1344\nNaN", "typedFloat": "-0,NaN,Infinity,-Infinity,0,-0,Infinity",
                "typedLength": "64.125\n12.125\n18.125 19\n15.125 35",
                "typedPrototype": "128.125\n40.125 21\n128.125",
                "typedResize": "180.125 150.125\n84.125 0.125\n188.125 100.125",
                "typedHigh": "1,2,3,4,2147483647,2147483648,2147483649,4294967294,4294967295",
                "typedClamped": "1,2,3,4,0,2,2,4,126,128,128,254,254,255,0,1,0,255,0,0,0,255",
                "shapeLayout": "32.125\n96.125\n256.125\n320.125",
                "shapeEffects": "64.125\n528.125 32\n160.125 64\nthrow Error proxy",
                "shapeLength": "128\n16", "point": "76.125\n176.125",
                "entryMath": "-2,4,2.5,12,-4,20,12.5,28,-9,17.5",
                "entryBool": "true,true,true,true,false,true,false,true,false",
                "entryBoolExit": "true,true,true,true,true,true,false",
                "entryRef": "true true true true true 13",
                "entryLoop": "0,0,0,0,0,1.5,0,248,68",
                "entryNested": "0,0,0,0,0,3,30,252,2040",
                "entryGuard": "4 6 8 10 12 NaN 24 1 14",
                "entryBackoff": "77777xxxx" + "7" * 16 + "x" + "7" * 33 + "xxxx" + "7" * 17,
                "entryConstructor": "true true true true true",
                "callInline": "-1.25,1.75,3.25,-2.75,0.25,4.75,-4.25,6.25",
                "callDirect": "-2.5,2.5,4.5,-4.5,0.5,6.5,-6.5,8.5",
                "callBranch": "-2.5,2.5,4.5,-4.5,0.5,6.5,-6.5,8.5",
                "callPhi": "0.03125,3.125,6.125,-1.5,0,NaN,Infinity,-Infinity",
                "callTail": "0.125,1.25,1.75,-0.25,-0,NaN,Infinity,-Infinity",
                "callLarge": "-0.375,4.625,13.125,3.125,0.125,25.625,10.625,42.125",
                "callArity": "NaN,NaN,NaN,NaN,NaN",
                "callArities": "1.25,2.25,3.25,4,0.25,3.25,9,4.25",
                "callMixed": "3.4375,4.9375,6.4375,-3.6875,1.9375,6.4375,-5.1875,7.9375",
                "callCaptured": "2.5,3.5,4.5,-1.5,1.5,4.5\n3.25\n-3.5",
                "callGlobal": "1.25,2.25,3.25,4.25,5.25\n5 1\n7.25",
                "callTarget": "1.75,3.25,4.75,6.25,7.75\n4.5 45 6.25\nTypeError",
                "callInlineExit": "4.5,5.5,6.5,7.5,8.5,2147483650.5,10.5\n7 10.125",
                "callDirectExit": "4.5,5.5,6.5,7.5,8.5,2147483650.5,10.5\n7 10.125",
                "callBranchExit": "4.5,5.5,6.5,7.5,8.5,2147483650.5,10.5\n7 10.125",
                "callObject": "-3.75 -2.75 -1.75 -0.75 2.8125 -2.875 2\n5.25 4.25 7 11",
                "callObjectBranch": "1 1 1 5 4 1",
                "callObjectGuard": "5 5 5 5 11\n7 1\n13 3\n11 3",
                "callObjectDirect": ("2.75 4.875 7.5 10.625\n25.75 3.125 19.375\n"
                                     "10.625 3 3.25 0.25\n25.75 3 2.75"),
                "callMethodDirect": ("29.25 38.25 49.25 62.25\n47.25 4\n"
                                     "4611686031312290000 2147483647\n42.25 1\n49.25 2"),
                "callMethodThisDirect": "-3.75,3.75,15.75,32.25,53.25,0.75 3.25",
                "callMethodOwn": "5.25 5.25 5.25 5.25 5.25\n9.75\n5.25\n5.25 1\n5.25 1\nTypeError",
                "callMethodProto": ("5.25 5.25 5.25 5.25 5.25\n9.75\n5.25\n5.25 1\n"
                                    "42.25\n3.25\n5.25 1\nTypeError"),
                "callMethodExit": "4.5 4.5 4.5 4.5\n2147483648.5 5\n-2.5 6",
                "callMethodArgExit": "3,5,7,9,11,2147483654,15\n7",
                "callMethodLoop": "1136.25 33.25",
                "mathIntrinsic": ("0.5,0.5,1.5,0,0,NaN,Infinity,2147483648\n"
                                  "0.5,1.5,2.5,-0,-0,-0,NaN,NaN,-Infinity,-3,-2\n"
                                  "1.5,2.5,3.5,-0,0,0,NaN,NaN,Infinity,1.25,3.5\n"
                                  "1.5,2.5,3.5,-0,0,0,NaN,NaN,Infinity,1.25,2"),
                "mathTarget": "1.75,2.75,3.75,4.75,5.75\n-6.75\n4.75 1\n-6.25\n6.75 1",
                "numberType": "1.75,-1.25,3.75,4.75,0.25,NaN,Infinity,-1,-1,-1,-1,7.25",
                "permutation": ("true label true\nlabel true true\nlabel true true\n"
                                "true true true 17\n4 undefined true"),
                "denseObjects": "320.25\n324.25\n324.25 1\n330.25\n325.25 2\nTypeError\n324.25",
                "densePending": "197.25 1 7",
                "inlineGlobalTree": "16896\n16384\n16896 128\nReferenceError\n16896",
                "inlineTree": "4839040\n2432 128\n28544 128",
                "inlineMethodTree": "4128\n4064\n4128",
                "inlineTreeExit": "6624 64\nNaN 128\n6880 192",
                "inlineTreeOverflow": "7 8 9 10\n2147483653 2147483651 2147483648\n11 8",
                "splitBackedges": "12384 496",
                "inlineOptions": "6208\n6272\n6208 64\n6208 64",
                "inlineClosureTDZ": "ReferenceError\n55",
                "inlineShallowHelper": "5504",
                "inlineRing": ("0,94,0 47,46,48 1\n29,28,30 2\n40,39,41 2 3\n44,45,45 4\n"
                               "2147483647,27,29 5\n13,12,14 5"),
                "inlineHotPrefix": "992 1 16\n74 " + "68," * 14 + "68 20 51\n536 20 59",
                "inlineStringLoop": "13632 4233088",
                "inlineStringBranch": "20015,67,20015,67,20015,67,20015\n257 68",
                "inlineStringExit": "91,123,93,125,95,NaN,97,NaN,130 9",
                "inlineStringTarget": "90 90 90 90 90\n5 1\n90 2\nTypeError\n90 2",
                "inlineNestedLoop": "320 2400 66 68\n6880 66 132",
                "inlineNestedGuard": "3 4 5 6 7\n10 6\n14 1 7\n20 2 8\nTypeError 9\n22 2 10",
                "inlineNestedString": "66,67,66,67,66\n257 NaN 89\n100 1",
                "inlineMixedPaths": "136,20275,138,20277,140 6\nNaN 157 8",
                "partialAscii": "true true false true false true true true false",
                "partialScratch": "8/1 8/1 7/0 7/1 8/3\nundefined/0 97/1 20013/2\n"
                                  "8/1 8/1 8/1 undefined/0 97/1 20013/2",
                "partialAlias": "7 8 9 10 11 7/6/6 90 7",
                "partialWiden": "2 2 2 2 75 1.5 76 2\n2 86 1",
                "stringRead": "68 258 3 258 20016 55360 56838 3\nNaN NaN NaN 68 258 20016 67",
                "stringTarget": "55357 55357 55357 55357 55357\n128515\n2\n55357 1\n90 1",
                "stringExit": "98 98 98 98 NaN 5\n20013 NaN 90 8\n120 9 1",
                "nestedRead": "3 3 3 3 3\n9\n15\n11 1\n23 3\nTypeError\n9 5",
                "nestedAlias": "3 3 3 3 4 2\n20 12 20 3",
                "nestedIdentity": "true true true true false\ntrue false\nfalse\ntrue",
                "nestedWalk": "8256\n7478 2\n1596 2",
                "nestedNullTail": "0\n60\n0 1\ntrue\n60",
                "nestedStack": "3\n9\n72 1",
                "argCoerce": "4,4,4,4,4,-2147483644,3,4,5,4,4,5,4,4,4,4 16",
                "argSpread": ("24,124,94,114,406,506,-46,-1073741800\n"
                              "3,3,5,6,7,8,1,-1610612734"),
                "argCarry": "4,4,4,4,5,10,40,2084 2147483656",
                "callLoop": "342", "callSpillInt": "55440.125", "callSpillFloat": "55568.125",
                "callAlternate": "128 128",
                "entryOverflow": "2.5 3.5 4.5 5.5 6.5 2147483648.5 6 2147483648.5 7.5 7",
                "entryArray": "4 5 6 7 8 8 16 1 20 17",
                "entryRead": "1,1,1,1,1,2,3,4,1,2,3,4,5,1",
                "entryWrite": "3,5,7,9,11,4,5,13,6,7\n13 6 10 7 20",
                "entryMethod": "true true 1 6\ntrue 5 2147483648\ntrue 8 7\nTypeError\ntrue 6 9",
                "entryAlias": "0 0 0 0 3.5 2 6.5 5.5",
                "entryAssign": "1.5 2.5 3.5 4.5 5 true NaN NaN -Infinity 8 -Infinity",
                "entryStore": "undefined 5 undefined 6\nTypeError 6\nproxy 3 27\n11 13 15",
                "storeLoop": "51 7 53\n65508 32767",
                "deadPhi": "6,0,250 64,0,192 65,0,3", "pair": "1792 1799760011",
                "exitMul": "number 0\nnumber -0", "exitUnsigned": "7 4294967295",
                "exitDeep": "8128,8523,128 8128,2147491773,128 8128,8523,128"}
    native = functions = 0
    for case in cases:
        reference, _ = run(qjs, "off", *case)
        require(reference and reference == expected.get(case[0], reference),
                f"{case}: unexpected reference output: {reference}")
        for mode in ("profile", "on"):
            actual, stats = run(qjs, mode, *case)
            require(actual == reference,
                    f"{case} ({mode}): expected\n{reference}\ngot\n{actual}\n{stats}")
            if mode == "profile":
                profiled_calls = stats["calls"]
                profiled_edges = stats["backedges"]
            elif (case[0] in CALLS or case[0] in INTRINSICS or case[0] in DENSE_OBJECTS or
                  case[0] in REGIONS or case[0] in INLINE_PATHS):
                require(stats["calls"] == profiled_calls,
                        f"{case}: expected {profiled_calls} logical calls: {stats}")
                require(stats["iterations"] + stats["backedges"] == profiled_edges,
                        f"{case}: expected {profiled_edges} logical backedges: {stats}")
            native += int(stats["iterations"] > 0)
            functions += int(stats["function_returns"] > 0)
    print(f"{len(cases)} cases matched in all modes, {native} cases ran native iterations, "
          f"{functions} cases completed native function calls")


def numeric_loop(rng, arrays):
    """Exercise mixed phis, double arithmetic and potentially aliased arrays."""
    n = rng.choice([39, 113, 421, 5123])
    scale = rng.choice([-0.25, 0.125, 0.5, 1.5])
    if arrays:
        values = [str(rng.randrange(-32, 32) / 4) for _ in range(16)]
        values[rng.randrange(16)] = rng.choice(["-0", "NaN", "Infinity", "-Infinity", "3.75"])
        target = rng.choice(["a", "a.slice()"])
        init = f"a=[{','.join(values)}],b={target},k=0"
        body = (f"k=i&15;b[k]=a[(k+{rng.randint(1, 15)})&15]*{scale};"
                "s+=a[k];")
        result = "[s].concat(a,b)"
    else:
        bit = 1 << rng.randrange(5)
        divisor = rng.choice([0.0, 1.5, 2.0, -2.5, 4.25])
        init = "a=-0.125,b=0.375,t=0.25"
        body = (f"t=(i&{bit})?a+{scale}:i;a=b-i*{scale};b=t/{divisor};"
                "if(a<b)s+=a;else s-=b;")
        result = "[s,a,b,t]"
    return (f"(function(){{var i=0,s=0.0625,{init};while(i<{n}){{{body}i++;}}"
            f"print({result}.map(x=>Object.is(x,-0)?'-0':String(x)).join(','));}})();")


def view_loop(rng):
    """Mix view widths, aliased storage and numeric properties at varying offsets."""
    n = rng.choice([33, 113, 421, 5123])
    source, target = rng.choice(VIEWS), rng.choice(VIEWS)
    values = [str(rng.randrange(-1024, 1024) / 4) for _ in range(16)]
    values[rng.randrange(8, 16)] = rng.choice(["-0", "NaN", "Infinity", "-Infinity", "4294967295"])
    # Include distinct, potentially narrower views of the same bytes.
    widths = {"Int8": 1, "Uint8": 1, "Uint8Clamped": 1, "Int16": 2, "Uint16": 2,
              "Int32": 4, "Uint32": 4, "Float32": 4, "Float64": 8}
    alias = rng.randrange(5)
    if alias == 0:
        dst = "a"
    elif alias == 1 and widths[source] >= widths[target]:
        dst = f"new {target}Array(a.buffer,0,16)"
    else:
        dst = f"new {target}Array(16)"
    fields = [f"scale:{rng.choice([-0.25, 0.125, 0.5])}",
              f"bias:{rng.choice([-9.5, 0.5, 1, 256])}", "unused:'x'", "padding:42"]
    rng.shuffle(fields)
    return (f"(function(){{var i=0,k=0,s=0.125,p={{{','.join(fields)}}},"
            f"a=new {source}Array([{','.join(values)}]),b={dst};"
            f"while(i<{n}){{k=i&15;b[k]=a[(k+{rng.randint(1, 15)})&15]*p.scale+p.bias;"
            "s+=b[k];i++;}print([s].concat(Array.from(a),Array.from(b))"
            ".map(x=>Object.is(x,-0)?'-0':String(x)).join(','));})();")


def stress_batch(qjs, sources, start, check_calls=False):
    output = []
    for mode in (("profile", "on") if check_calls else ("off", "on")):
        result = subprocess.run([qjs, "--jit=" + mode, "--jit-threshold=1",
                                 "--jit-stats", "--script", "-"],
                                input="\n".join(sources), text=True,
                                capture_output=True, timeout=60)
        require(result.returncode == 0, f"batch {start} ({mode}): {result.stderr}")
        output.append(result.stdout.splitlines())
        require(len(output[-1]) == len(sources), f"missing output in batch {start}")
        stats = json.loads(result.stderr.split("JIT ")[-1])
        if mode == "profile":
            total_calls = stats["calls"]
            total_edges = stats["backedges"]
    for j, (before, after) in enumerate(zip(*output)):
        require(before == after,
                f"case {start+j}: {sources[j]}\nexpected {before}\ngot {after}")
    if check_calls:
        require(stats["calls"] == total_calls, f"batch {start}: inconsistent logical call count")
        require(stats["iterations"] + stats["backedges"] == total_edges,
                f"batch {start}: inconsistent logical backedge count")
    return stats


def check_codegen(qjs):
    for name in ("runtime", "optimize", "allocation", "escape", "traversals", "profitability",
                 "regions", "pressure", "constructor", "dispatch", "proxy17", "presence"):
        ref = None
        for mode in MODES:
            proc = subprocess.run([qjs, f"--jit={mode}", "--jit-stats", "--jit-threshold=4",
                                   SCRIPT.with_name(name + ".js")], timeout=30,
                                  text=True, capture_output=True)
            require(not proc.returncode, f"{name}/{mode}: {proc.stderr}")
            if ref is None:
                ref = proc.stdout
            require(ref and ref == proc.stdout, f"{name}/{mode}: output mismatch")
            stats = json.loads(proc.stderr.split("JIT ")[-1])
            if mode == "profile":
                profile = stats
        require(stats["calls"] == profile["calls"] and
                stats["iterations"] + stats["backedges"] == profile["backedges"] and
                not stats["compile_failures"] and stats["mapped_bytes"] <= stats["peak_mapped_bytes"],
                f"{name}: inconsistent JIT counters: {stats}")
        if name == "runtime":
            require(stats["object_sites"] >= 3 and stats["objects_created"] >= 240 and
                    stats["slice_sites"] >= 2 and stats["slices_created"] >= 90 and
                    stats["runtime_calls"] >= 100 and stats["runtime_errors"] and
                    stats["method_misses"] >= 2, f"runtime operations missing: {stats}")
        elif name == "allocation":
            require(stats["objects_created"] >= 300, f"missing literal allocation: {stats}")
        elif name == "escape":
            require(stats["virtual_argument_sites"] >= 4 and
                    stats["inlined_calls"] >= stats["elided_allocations"] >= 130000 and
                    stats["iterations"] >= 130000 and stats["interrupts"] and stats["store_loops"],
                    f"missing virtual arguments or OSR: {stats}")
        elif name == "regions":
            require(ref.strip() == "524008" and stats["compiled"] == 2 and
                    stats["iterations"] > 11800 and stats["entries"] < 32 and
                    stats["backedges"] < 32 and stats["float_loops"] == 2,
                    f"missing outer OSR or nested phi widening: {stats}")
        elif name == "pressure":
            require(stats["compiled"] >= 9 and stats["iterations"] >= 550 and
                    stats["typed_loops"] >= 3 and stats["overflows"] and stats["string_ops"],
                    f"missing wide slots, checked conversions or narrow loads: {stats}")
        elif name == "profitability":
            require(stats["function_skips"] > 1000 and stats["guard_misses"] < 100 and
                    stats["hot_path_skips"] > 900 and stats["iterations"] > 63000 and
                    stats["function_compiled"] == 1 and stats["inlined_calls"] > 2000 and
                    stats["function_returns"] - stats["inlined_calls"] > 700,
                    f"missing backoff, inlining or native recovery: {stats}")
        elif name == "traversals":
            require(stats["direct_calls"] and stats["unboxed_args"] >= 8 * stats["direct_calls"] and
                    stats["iterations"] > 500, f"missing guarded traversal or call: {stats}")
        elif name == "presence":
            require(stats["intrinsic_calls"] >= 50000 and stats["function_returns"] >= 50000,
                    f"missing native existence checks: {stats}")
        elif name == "optimize":
            require(stats["iterations"] >= 200 and stats["array_exits"] and
                    stats["typed_exits"] and stats["string_ops"], f"missing native guards: {stats}")
        print(ref.strip())


def stress_materialization(qjs, count):
    rng = random.Random(723)
    stats = Counter()
    for start in range(0, count, 100):
        sources = []
        for _ in range(min(100, count - start)):
            ops = ("a", "b", "a+b", "a*b", "a-b", "a<b", "o", "o.x", "a/b", "b*0.25")
            fields = [rng.choice("xyzw") + ":" + rng.choice(ops)
                      for _ in range(rng.randint(1, 6))]
            fields.append("last:a+1")
            a = rng.choice([-2147483648, -3, 0, 1, 7, 2147483647])
            b = rng.randint(-12, 12)
            # Re-enter after an overflow, change the slice endpoints and
            # observe data properties, reference identity and exceptions.
            sources.append("(function(){"
                f"function make(a,b,o){{return {{{','.join(fields)}}}}}"
                "function cut(s,i,j){return s.slice(i,j)}"
                "function length(s,i,j){return s.slice(i,j).length}"
                "function call(f,x){return f({v:x+1})}"
                "function sink(p){if(p.v<0)throw p.v; return p.v+2}"
                "let o={x:3.25},s='ab\\u4e2d\\ud834\\udd1exyz',r=[];"
                f"for(let [a,b] of [[1,2],[{a},{b}],[5,3]]){{"
                "let p=make(a,b,o);r.push(p,p.x===o,cut(s,a,b),length(s,a,b));"
                "try{r.push(call(sink,a))}catch(e){r.push('error',e)}}"
                "print(JSON.stringify(r))})();")
        stats.update(stress_batch(qjs, sources, start, check_calls=True))
    require(stats["objects_created"] and stats["slices_created"] and stats["runtime_calls"],
            f"no native materialization: {stats}")
    print(f"{count} generated allocation and call cases matched, {stats['objects_created']} objects, "
          f"{stats['slices_created']} slices, {stats['runtime_calls']} runtime calls")


def numeric_function(rng):
    """Change field offsets and aliases on repeated calls to the same bytecode."""
    targets = ("a.x", "a.y", "b.x", "b.y", "s", "t")
    operands = targets + ("x", "i", "j", "n", "0.5", "1")

    def expr(ops="+-*/"):
        return rng.choice(operands) + rng.choice(ops) + rng.choice(operands)

    def update():
        return rng.choice(targets) + rng.choice(("=", "+=", "-=")) + expr() + ";"

    depth = rng.randrange(3)
    body = f"if ({expr('<>')}) return {expr()};"
    if depth:
        body += "while(i<n){"
        if depth == 2:
            body += "j=0;while(j<=i){j++;"
    for _ in range(rng.randint(1, 4)):
        body += f"if ({expr('<>')}) {{{update()}}} else {{{update()}}}"
    if depth:
        body += ("}" if depth == 2 else "") + "i++;}"
    layouts = rng.sample(("xyp", "yxp", "xpy", "ypx", "pxy", "pyx"), 3)
    decls = []
    for name, layout in zip("abc", layouts):
        fields = ",".join(f"{k}:{rng.randrange(-128, 128)}" for k in layout)
        decls.append(f"var {name}={{{fields}}};")
    calls = []
    for a, b in ("ab", "aa", "bc", "cc", "ca", "ba", "ab"):
        x = rng.choice(("0.125", "-0", "NaN", "Infinity", "-2147483648", "2147483647"))
        calls.append(f"f({a},{b},{x},{rng.randrange(1, 6)}),a.x,a.y,a.p,b.x,b.y,b.p,c.x,c.y,c.p")
    return (f"(function(){{{''.join(decls)}function f(a,b,x,n){{var i=0,j=0,s=0.125,t=0.25;"
            f"a.x+=x;{body}return s+t+({expr()});}}print([{','.join(calls)}]"
            ".map(x=>Object.is(x,-0)?'-0':String(x)).join(','));})();")


def stress_functions(qjs, count):
    rng = random.Random(123456)
    stats = Counter()
    for start in range(0, count, 100):
        sources = [numeric_function(rng) for _ in range(min(100, count - start))]
        stats.update(stress_batch(qjs, sources, start))
    if count >= 100:
        require(stats["function_returns"] and stats["store_loops"] and stats["shape_extensions"],
                "stress test missed native returns, write guards or polymorphic layouts")
    print(f"{count} generated functions matched, {stats['function_compiled']} entry versions, "
          f"{stats['function_returns']} native returns, {stats['function_exits']} side exits, "
          f"{stats['shape_extensions']} shape extensions")


def numeric_caller(rng, large):
    """Nest two leaf calls, then vary their targets and numeric types."""
    def expr():
        return "x" + rng.choice("+-*/") + rng.choice(("x", "y", "0.25", "2"))

    def arg():
        return rng.choice(("x", "y", "x-i", "i", "s", "i+0.5"))

    sign = rng.choice("<>")
    op = rng.choice("+-*")
    x = rng.choice(("-0", "NaN", "Infinity", "-Infinity", "2147483647", "-2147483648"))
    args = ("a,b,5,2", "a,b,-3,1", f"a,b,{x},-0", "b,a,2,3", "a,b,0.25,0.125")
    calls = ",".join(f"run({values})" for values in args)
    extra = "+(x-x)" * 10 if large else ""
    return (f"(function(){{function a(x,y){{return {expr()};}}"
            f"function b(x,y){{if(x{sign}y)return {expr()}{extra};return {expr()};}}"
            "function run(f,g,x,y){var s=0.125;for(var i=0;i<9;i++){"
            f"s=s{op}f(g({arg()},{arg()}),{arg()})+g({arg()},{arg()});"
            f"}}return s;}}print([{calls}]"
            ".map(x=>Object.is(x,-0)?'-0':String(x)).join(','));})();")


def object_caller(rng):
    """Vary object layouts, aliases, branch directions and method replacement."""
    operands = ("this.x", "this.y", "p.x", "p.y", "k")

    def expr():
        a, b = rng.sample(operands, 2)
        return a + rng.choice("+-*/") + b

    def number():
        return rng.randrange(-31, 32, 2) / 8

    if rng.randrange(2):
        init = f"var a=Object.create({{step}});a.x={number()};a.y={number()};"
        restore = "delete a.step"
    else:
        init = f"var a={{step,x:{number()},y:{number()}}};"
        restore = "a.step=step"
    limit = rng.choice(("-0", "NaN", "Infinity", "-Infinity", "2147483647"))
    args = (f"a,b,{number()}", f"a,a,{number()}", f"b,a,{number()}", f"a,b,{limit}")
    calls = ",".join(f"run(leaf,{values}),a.x,b.x" for values in args)
    return (f"(function(){{function step(p,k){{if({rng.choice(operands)}{rng.choice('<>')}k)"
            f"return {expr()};return {expr()};}}"
            "function leaf(a,b,x){return a.x*x+b.y;}"
            "function other(p,k){return this.y-k;}"
            f"{init}var b={{y:{number()},x:{number()},step}};"
            "function run(fn,a,b,k){var s=0.125;for(var i=0;i<6;i++){"
            "a.x+=0.25;s+=fn(a,b,k);b.x-=0.125;s+=a.step(b,k);}return s;}"
            f"print([{calls},(a.step=other,run(leaf,a,b,1.25)),"
            f"({restore},run(leaf,a,b,0.5)),a.x,b.x]"
            ".map(x=>Object.is(x,-0)?'-0':String(x)).join(','));})();")


def stress_calls(qjs, count):
    rng = random.Random(20261222)
    stats = Counter()
    for start in range(0, count, 100):
        sources = [object_caller(rng) if i % 3 == 2 else numeric_caller(rng, i % 3 == 1)
                   for i in range(start, min(start + 100, count))]
        stats.update(stress_batch(qjs, sources, start, check_calls=True))
    if count >= 10:
        require(stats["direct_calls"] and stats["inlined_calls"] and stats["call_misses"],
                "stress test missed direct calls, inlining or target changes")
        require(stats["block_inlined_calls"] and stats["object_calls"] and stats["method_calls"],
                "stress test missed multiblock inlining, object arguments or method calls")
    print(f"{count} generated callers matched, {stats['direct_calls']} direct calls, "
          f"{stats['inlined_calls']} inlined calls ({stats['block_inlined_calls']} multiblock), "
          f"{stats['object_calls']} object calls, {stats['method_calls']} method calls, "
          f"{stats['call_misses']} target misses ({stats['method_misses']} methods), "
          f"{stats['call_exits']} call exits")


def region_function(rng):
    """Recover nested aliases and strings after bounds checks and partial exits."""
    def node(first):
        width = 256 if first == "A" else 65536
        tail = "".join(chr(rng.randrange(width)) for _ in range(rng.randrange(2, 8)))
        fields = [f"x:{rng.randrange(-256, 256)}", f"text:{json.dumps(first + tail)}", "pad:7"]
        rng.shuffle(fields)
        return "{" + ",".join(fields) + "}"

    sign, op = rng.choice("<>"), rng.choice("+-*")
    limit = rng.randrange(256, 8192)
    index = rng.choice(("1.5", "NaN", "2147483647", "-0", str(rng.randrange(1, 8))))
    a, b = node("A"), node("\u4e2d")
    return (f"(function(){{var a={a},b={b},p={{node:a,count:0}};"
            "function f(p,i){var n=p.node,s=n.text,x=s.length+n.x;p.count++;"
            f"var c=s.charCodeAt(i);if(c{sign}{limit})return c{op}x;"
            "return [n.x,c,s.length,p.count].join('/');}"
            "var results=[f(p,0),f(p,1),f(p,-1),(p.node=b,f(p,0)),"
            f"f(p,1),f(p,{index}),(p.node=a,f(p,0)),p.count];"
            "print(results.join(','));})();")


def stress_regions(qjs, count):
    rng = random.Random(73001)
    stats = Counter()
    for start in range(0, count, 100):
        sources = [region_function(rng) for _ in range(min(100, count - start))]
        stats.update(stress_batch(qjs, sources, start, check_calls=True))
    if count >= 10:
        require(all(stats[k] for k in REGION_FIELDS),
                "stress test missed partial returns, exits, strings or nested paths")
    print(f"{count} generated partial functions matched, {stats['partial_returns']} partial returns, "
          f"{stats['partial_exits']} partial exits, {stats['string_ops']} string operations, "
          f"{stats['nested_reads']} nested reads")


def inline_caller(rng):
    """Combine guarded calls, shuffled properties and a store that may alias a nested read."""
    def node(wide):
        width = 65536 if wide else 256
        text = "".join(chr(rng.randrange(width)) for _ in range(rng.randrange(2, 8)))
        fields = [f"text:{json.dumps(text)}", f"x:{rng.randrange(-64, 64)}",
                  f"y:{rng.randrange(-16, 16)}", "padding:17"]
        rng.shuffle(fields)
        return "{" + ",".join(fields) + "}"

    a, b = node(False), node(True)
    test = rng.choice(("i<0", "i&1", "i>=s.length"))
    op, sign = rng.choice("+-*"), rng.choice("+-")
    index = rng.choice(("1.5", "-0", "2147483647", "NaN", "2"))
    delta = rng.choice(("-1", "1", "0.25"))
    return (f"(function(){{var a={a},b={b},p={{inner:a}};"
            f"function code(s,i){{if({test})return s.length;return s.charCodeAt(i);}}"
            f"function score(p){{return p.inner.x{op}p.inner.y;}}"
            f"function run(f,g,p,q,i){{q.x+={delta};return "
            f"f(q.text,i){sign}g(p)+f(p.inner.text,i+1);}}"
            "var results=[run(code,score,p,b,0),run(code,score,p,a,1),"
            "(p.inner=b,run(code,score,p,a,-1)),run(code,score,p,b,0),"
            f"run(code,score,p,a,{index}),run(code,score,p,b,8),"
            "(p.inner=a,run(code,score,p,a,0)),a.x,b.x];"
            "print(results.map(x=>Object.is(x,-0)?'-0':String(x)).join(','));})();")


def stress_inlined_paths(qjs, count):
    rng = random.Random(83001)
    stats = Counter()
    for start in range(0, count, 100):
        sources = [inline_caller(rng) for _ in range(min(100, count - start))]
        stats.update(stress_batch(qjs, sources, start, check_calls=True))
    if count >= 10:
        require(stats["string_inlined_calls"] and stats["nested_inlined_calls"] and
                stats["block_inlined_calls"] and stats["call_exits"],
                "stress test missed guarded inlining or call exits")
    print(f"{count} generated path callers matched, {stats['string_inlined_calls']} string calls, "
          f"{stats['nested_inlined_calls']} nested calls, {stats['call_exits']} call exits")


def stress(qjs, count):
    """Generate bounded loops with independent branch and register pressure."""
    rng = random.Random(20261221)
    compiled = iterations = floats = arrays = typed = shapes = 0
    for start in range(0, count, 100):
        sources = []
        for j in range(min(100, count - start)):
            if j % 5 == 4:
                sources.append(view_loop(rng))
                continue
            if j % 5 >= 2:
                sources.append(numeric_loop(rng, arrays=j % 5 == 3))
                continue
            names = [f"a{i}" for i in range(rng.randint(3, 18))]
            init = ",".join(f"{name}={rng.randint(-127, 127)}" for name in names)
            body = []
            for _ in range(rng.randint(1, 4)):
                a, b, c = rng.sample(names, 3)
                op = rng.choice(["+", "-", "^", "&", "|", "<<", ">>", "*"])
                bit = 1 << rng.randrange(6)
                body.append(f"if ((i^{a})&{bit}) {{ {b}={c}{op}i; {a}^={b}; }}"
                            f"else {{ {a}+={c}; {b}=i&1?{a}:{c}; }}")
            n = rng.choice([33, 80, 511, 5555])
            # Keep all variables observable, including the sign of zero.
            sources.append(f"(function(){{var {init},i=0;while(i<{n}){{"
                           + "".join(body) + "i++;}print(["
                           + ",".join(names) + "].map(x=>Object.is(x,-0)?'-0':x).join(','));})();")
        stats = stress_batch(qjs, sources, start)
        compiled += stats["compiled"]
        iterations += stats["iterations"]
        floats += stats["float_loops"]
        arrays += stats["array_loops"]
        typed += stats["typed_loops"]
        shapes += stats["shape_loops"]
    require(compiled > 0 and iterations > 0, "stress test never ran native code")
    if count >= 4:
        require(floats and arrays, "stress test missed floating point or arrays")
    if count >= 5:
        require(typed and shapes, "stress test missed typed arrays or properties")
    print(f"{count} generated loops matched, {compiled} compiled, "
          f"{floats} float, {arrays} array, {typed} typed, {shapes} shape, "
          f"{iterations} native backedges")


def bench(qjs, rounds, baseline, previous):
    if hasattr(os, "sched_getaffinity"):
        cpu = min(os.sched_getaffinity(0))
        os.sched_setaffinity(0, {cpu})
        print(f"CPU {cpu}")
    modes = (("base",) if baseline else ()) + (("prev",) if previous else ()) + MODES
    ref = modes[0]
    print(f"Default threshold, {rounds} processes per mode, median ns/iteration and first-call us")
    print("kernel    " + "".join(f"{m:>8}" for m in modes)
          + f"  {ref}/on   first_{ref}  first_on  p95_jit_us   code_B")
    for case in ("sum", "letAdd", "letSub", "countdown", "merge",
                 "floatMath", "access", "lengthSum", "transform",
                 *TYPED_BENCH, "field", "point", "remainder"):
        rows = {mode: [] for mode in modes}
        for i in range(rounds):
            for mode in (modes if i % 2 == 0 else modes[::-1]):
                if mode in ("base", "prev"):
                    binary = baseline if mode == "base" else previous
                    out, stats = run(binary, "base", case, "bench")
                else:
                    out, stats = run(qjs, mode, case, "bench")
                if mode == "on" and case not in INTERPRETED and case not in UNSUPPORTED_LOOPS:
                    require(stats["iterations"] >= 2000000,
                            f"{case}: insufficient native iterations: {stats}")
                rows[mode].append(dict(json.loads(out), code=stats["code_bytes"],
                                       jit_us=stats.get("compile_ns", 0) / 1000))
        results = {r["first"] for mode in modes for r in rows[mode]}
        require(len(results) == 1, f"{case}: different benchmark results: {results}")
        times = [median(r["ns"] for r in rows[m]) for m in modes]
        cold_off, cold_on = [median(r["firstUs"] for r in rows[m])
                             for m in (ref, "on")]
        code = median(r["code"] for r in rows["on"])
        # Nearest rank of total analysis + compilation time per process.
        p95 = sorted(r["jit_us"] for r in rows["on"])[(95 * rounds - 1) // 100]
        print(f"{case:10}" + "".join(f"{t:8.2f}" for t in times)
              + f" {times[0]/times[-1]:7.2f}x"
              f" {cold_off:10.2f} {cold_on:9.2f} {p95:11.2f} {code:8.0f}")

    # Include VM startup, data creation and formatting in the process time.
    elapsed = {m: [] for m in modes}
    results = set()
    for i in range(rounds):
        for m in (modes if i % 2 == 0 else modes[::-1]):
            binary = {"base": baseline, "prev": previous}.get(m, qjs)
            start = time.perf_counter_ns()
            out, _ = run(binary, "base" if m in ("base", "prev") else m, "normalize", "bench")
            elapsed[m].append((time.perf_counter_ns() - start) / 1e6)
            results.add(out)
    require(len(results) == 1, "normalization results differ")
    print("normalize, median end-to-end ms", " ".join(
        f"{m}={median(elapsed[m]):.2f}" for m in modes))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("qjs", type=Path)
    parser.add_argument("--baseline", type=Path, help="separate interpreter executable for --bench")
    parser.add_argument("--previous", type=Path, help="older executable in its default mode for --bench")
    parser.add_argument("--stress", type=int, default=0, metavar="COUNT",
                        help="compare COUNT loops, COUNT//5 functions and COUNT//10 each of "
                             "callers, partial functions, path callers and allocation cases with the interpreter")
    parser.add_argument("--bench", nargs="?", type=int, const=5, default=0,
                        metavar="ROUNDS", help="run benchmarks (default 5 rounds)")
    options = parser.parse_args()
    binary = options.qjs.resolve()
    check(binary)
    check_codegen(binary)
    if options.stress:
        stress(binary, options.stress)
        if options.stress >= 5:
            stress_functions(binary, options.stress // 5)
        if options.stress >= 10:
            stress_calls(binary, options.stress // 10)
            stress_regions(binary, options.stress // 10)
            stress_inlined_paths(binary, options.stress // 10)
            stress_materialization(binary, options.stress // 10)
    if options.bench:
        bench(binary, options.bench, options.baseline.resolve() if options.baseline else None,
              options.previous.resolve() if options.previous else None)

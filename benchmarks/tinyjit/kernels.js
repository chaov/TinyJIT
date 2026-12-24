// Run one workload per process. Input construction and warm-up are untimed.
"use strict";

function integers(n) {
    let sum = 0;
    for (let i = 0; i < n; i++) sum += i & 255;
    return sum;
}

function doubles(n) {
    let x = 0.25;
    for (let i = 0; i < n; i++) x = x * 0.9999 + 0.125;
    return x;
}

function sumArray(n, values) {
    let sum = 0;
    for (let i = 0; i < n; i++) sum += values[i];
    return sum;
}

function square(x) {
    return x * x;
}

function calls(n, fn) {
    let sum = 0;
    for (let i = 0; i < n; i++) sum += fn(i & 63);
    return sum;
}

function objects(n, point) {
    let sum = 0;
    for (let i = 0; i < n; i++) {
        point.x = i & 255;
        sum += point.x + point.y;
    }
    return sum;
}

function strings(n, text) {
    let sum = 0;
    for (let i = 0; i < n; i++) sum += text.charCodeAt(i & 15);
    return sum;
}

function methods(n, handlers) {
    let sum = 0;
    for (let i = 0; i < n; i++) sum += handlers[i & 1].applyValue(i & 255);
    return sum;
}

function setup(name, n) {
    switch (name) {
    case "integer": return [integers];
    case "double": return [doubles];
    case "array":
    case "float64": {
        const values = name === "array" ? [] : new Float64Array(n);
        for (let i = 0; i < n; i++) values[i] = (i & 255) + 0.5;
        return [sumArray, values];
    }
    case "call": return [calls, square];
    case "object": return [objects, { x: 0, y: 7 }];
    case "string": return [strings, "0123456789abcdef"];
    case "method": return [methods, [
        { offset: 7, applyValue(x) { return this.offset + x; } },
        { scale: 3, applyValue(x) { return this.scale * x; } },
    ]];
    default: throw new Error("Unknown workload: " + name);
    }
}

const n = 1 << 20;
const [run, input] = setup(scriptArgs[1], n);
const warm = run(n, input);
const start = performance.now();
const result = run(n, input);
const ms = performance.now() - start;
if (!Number.isFinite(result) || result !== warm) throw new Error("Unstable result");
print(JSON.stringify({ result, ms }));

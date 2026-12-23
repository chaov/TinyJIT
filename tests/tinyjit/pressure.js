// A reused spill slot can hold dirty upper bits. Narrow loads must
// extend the value, including charCodeAt for either string width.
function fold(src, n, seed, salt) {
    var s = seed, k = 0, high = 0, a = 10, b = 20, c = 30, d = 40;
    for (var i = 0; i < n; i++) {
        k = i & 15;
        high = ((k * 16777216) ^ salt);
        s ^= high;
        s ^= src[k];
        a ^= k; b ^= a; c ^= b; d ^= c;
    }
    return s ^ d;
}
const chars = Function("return " + fold.toString().replace("src[k]", "src.charCodeAt(k)"))();
for (const C of [Int8Array, Uint8Array, Uint8ClampedArray, Int16Array, Uint16Array]) {
    const src = C.from({length: 16}, (_, i) => (i - 7) * 4239);
    print(fold(src, 29, 123, 1 << 27), fold(src, 83, 79, 2 << 26));
}
for (const text of ["abcdefghijklmnoP", "\u4e2d\u6587abcdefghijklmN"]) {
    print(chars(text, 29, 123, 1 << 27), chars(text, 83, 79, 2 << 26));
}

// Keep the former width limit as a positive case and exercise bit 63.
// The overflow case (65 slots) is in loops.js.
for (const count of [25, 62]) {
    const names = Array.from({length: count}, (_, i) => "v" + i);
    const init = names.map((v, i) => v + "=" + i).join(",");
    const body = names.map(v => v + "+=i;").join("");
    const many = Function("n", "var " + init + ",i=0;while(i<n){" +
        body + "i++;}return v" + (count - 1) + ";");
    print(many(32));
}

// Convert a reference or a number to truth only at a conditional.
// Retaining the expression result must preserve its identity and type.
function select(obj, n) {
    var hits = 0;
    for (var i = 0; i < n; i++) {
        if ((i & 1) ? obj : (i > 7)) hits++;
        if ((i & 2) ? (i === 3) : i) hits += 2;
    }
    return hits;
}
function retain(obj, x) { return x && obj; }
function mixed(src, n) {
    var sum = 0;
    for (var i = 0; i < n; i++) {
        var x = src[i & 3];
        sum += (x ^ 2.25) + (x << 1.75) + (x >> x) + (x >>> 2.75);
    }
    return sum;
}
const obj = {};
print(select(obj, 128), !obj);
for (const x of [true, 0, -0, NaN, 1, false, 2, undefined, ""]) {
    if (!Object.is(retain(obj, x), x && obj)) throw Error("retained operand");
}
print(mixed(new Float64Array([0.25, -1.5, 42.75, 3.25]), 96));
print(mixed(new Float64Array([NaN, Infinity, -Infinity, 1e40]), 96));

// A hot inner loop can finish at its first OSR test for many invocations.
// Give the same loop long trips later so that it must resume native work.
function scan(n) {
    let total = 0;
    for (let i = 0; i < n; i++) {
        const limit = i < 1024 ? 1 : 64;
        for (let j = 0; j < limit; j++) total += j;
        total += i % 2;
    }
    return total;
}

// Repeated entry guard failures must not permanently disable a hot site.
// Coercion is observable, so skipping compilation must still execute it.
function add(a, b) { return a + b; }
let hits = 0;
const operand = { valueOf() { hits++; return 2; } };
let sum = 0;
for (let k = 0; k < 2560; k++) {
    const input = k >= 64 && k < 1536 ? operand : 2;
    sum += add(input, 3);
}
if (hits !== 1472 || sum !== 12800) throw Error("guard fallback");

// A short guarded leaf can be too expensive as a standalone function.
// It must remain eligible for inlining under a loop-invariant guard.
function score(p) { return p.a - p.b; }
function accumulate(fn, p, n) {
    let result = 0;
    for (let i=0; i<n; i++) result += fn(p);
    return result;
}
const point = {a:9, b:2};
for (let i=0; i<256; i++) sum += score(point);
const value = scan(2048);
if (value !== 2065408 || accumulate(score, point, 2048) !== 14336)
    throw Error("loop result");
print("profitability checks passed", value, hits, sum);

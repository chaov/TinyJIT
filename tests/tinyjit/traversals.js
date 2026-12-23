// Each local owns an independently moving cursor. Exercise overlapping
// chains and restoring a cursor after an exit in the middle of the body.
function list(n, link = null) {
    while (n > 0) {
        link = {value:n, link};
        n--;
    }
    return link;
}

function pair(first, second) {
    let a = first, b = second, sum = 0;
    while (a && b) {
        sum += a.value + b.value;
        a = a.link;
        b = b.link;
    }
    return [sum, a ? a.value : -1, b ? b.value : -1].join(",");
}

const left = list(256), right = list(192, left.link);
print(pair(left, right), pair(left, left), pair(right, left));
let changed = right;
for (let i = 0; i < 120; i++) changed = changed.link;
let hits = 0;
Object.defineProperty(changed, "link", {get() { hits++; return null; }});
print(pair(left, right), pair(right, right), hits);
// Reassigned reference arguments require the outer loop to run in the
// VM. The leading arithmetic call can still finish before that loop.
function blend(a, b, c, d, e, f, g, h) {
    return a*b + c*d + e*f + g*h + (a-c)*(e-g);
}
function accumulate(n, p) {
    if (n < 0) return -n;
    let sum = blend(n, 0.5, 1, 2, 3, 4, 5, n);
    while (p) {
        sum += p.value;
        p = p.link;
    }
    return sum;
}
const data = {value: 7, link: {value: 9, link: null}};
let total = 0;
for (let i = -32; i < 64; i++) total += accumulate(i, data);
print(total);

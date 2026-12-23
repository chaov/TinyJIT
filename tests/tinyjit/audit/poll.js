// Shift the native callback poll onto a periodic interpreter interrupt.
Boolean(0);
function make(a, b) {
    return function leaf(ignored) { return a + b; };
}
function call(f, x) {
    return f(x + 0.25);
}
let f = make(11.25, 22.5);
for (let i = 0; i < 35000; i++) call(f, 7.5);

// One invocation. The inner loop heats up first, then the enclosing OSR
// site must execute both backedges without returning once per row.
function rows(n, m) {
    var s = 0, x;
    for (var i = 0; i < n; i++) {
        for (var j = 0; j < m; j++) {
            if ((j & 3) === 1) continue;
            if (j > i + 10) break;
            if (j & 1) x = i + j;
            else x = j * 0.5;
            s += x;
        }
    }
    return s;
}
print(rows(256, 48));

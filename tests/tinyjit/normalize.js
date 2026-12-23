// End-to-end workload. Include input construction, function calls, sqrt,
// normalization and result formatting in the process time.
function normalize(samples) {
    const n = samples.length;
    let sum = 0;
    for (let i = 0; i < n; i++) sum += samples[i];
    const mean = sum / n;

    let squares = 0;
    for (let i = 0; i < n; i++) {
        const delta = samples[i] - mean;
        squares += delta * delta;
    }
    const scale = Math.sqrt(squares / n);
    if (!scale) throw Error("constant signal");

    let outliers = 0;
    for (let i = 0; i < n; i++) {
        const z = (samples[i] - mean) / scale;
        samples[i] = z;
        if (z < -3 || z > 3) outliers++;
    }
    return {mean, scale, outliers};
}

const data = Array.from({length: 262144}, (_, i) =>
    ((i * 31) & 1023) / 64 + ((i & 255) ? 0 : 50));
print(JSON.stringify(normalize(data)), data[0], data[1], data[data.length - 1]);

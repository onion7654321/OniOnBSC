// stdin/out are reserved by some DAW hosts. Read and write the passed job paths.
const fs = require("node:fs");
const Essentia = require("./essentia.js-core.umd.js");
const wasm = require("./essentia-wasm.umd.js");

const input = fs.readFileSync(process.argv[2]);
const samples = new Float32Array(input.buffer, input.byteOffset, input.byteLength / 4);
const essentia = new Essentia(wasm);
const signal = essentia.arrayToVector(samples);
try {
    const estimate = (profile) => {
        const result = essentia.KeyExtractor(signal, true, 4096, 2048, 36, 3500,
            60, 25, 0.2, profile, 22050);
        return [result.key, result.scale, result.strength].join(" ");
    };
    fs.writeFileSync(process.argv[3], [estimate("edmm"), estimate("temperley")].join("\n"));
} finally {
    signal.delete();
}

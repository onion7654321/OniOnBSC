# OniOnBSC

OniOnBSC or OniOnBpmSCale is a small Windows VST3 to check the tempo and key of a loop. Drop a file on it or play audio through it in your DAW. Everything runs locally.

Modern is the default detector. Classic is handy when you want a second opinion. Sustained sounds can be tricky, and the tempo can come back at half or double what you expect.

## Build

From an MSYS2 UCRT64 shell with GNU Make and the MinGW C++ toolchain installed:

```sh
make -C src -j4 vst3
```

For the full Modern build, unpack ONNX Runtime 1.21.0 (Windows x64 CPU), Node.js 22 (Windows x64) and the npm package `essentia.js@0.1.3` into separate folders. Then run:

```sh
python tools/package_windows.py --node deps/node --onnxruntime deps/onnxruntime --essentia deps/package
```

The Windows ZIP ends up in `dist/`.

OniOnBSC is MIT licensed. Dependencies and artwork have [separate terms](THIRD_PARTY.md).

# OniOnBSC

An offline BPM and key analyzer for your DAW. Load a sample or play a passage in the host to measure its tempo and key. The plugin passes audio through unchanged.

## Install

Download the Windows x64 ZIP from Releases. Extract and copy the entire `OniOnBSC.vst3` folder to `C:\Program Files\Common Files\VST3`, then rescan VST3 plug-ins in your DAW. Replace the complete bundle when updating.

## Use

- **Modern** is the default. It uses Beat This! final0 INT8, Basic Pitch, and Essentia KeyExtractor. BPM can fall back to onset analysis if the runtime is unavailable. A tilde on a key marks an approximate estimate.
- **Classic** analyzes onsets and pitch with DSP. Its BPM search range is 40–240.
- Open or drop WAV, MP3, Ogg Vorbis, FLAC, or MIDI. A loaded file keeps separate results for each mode. Reload to recalculate. MIDI reads authored tempo and key metadata where available.
- For DAW playback, play the passage, then stop or wait about 1.5 seconds of silence. **Relative** shows the relative major or minor of the estimated key.
- Choose **Glass** or **Flat** in **Settings → UI**. Use **Save defaults** to apply settings to new instances. A DAW project also stores the setting for its instances.
- Settings contains Note spelling, BPM display, UI, and Tooltips.
- The Glass wordmark uses the locally installed iCiel Humble Hearts font for “BSC” on Windows when it is available. It uses Lexend otherwise.

## Build the Windows VST3

In an MSYS2 UCRT64 shell on Windows, install the C++ toolchain and GNU Make.

```sh
pacman -S --needed make mingw-w64-ucrt-x86_64-toolchain
make -C src -j4 vst3
```

The compiled module is under `bin/OniOnBSC.vst3/Contents/x86_64-win/`. To build the complete Modern bundle, unpack these dependencies into local folders:

- [ONNX Runtime 1.21.0 CPU Windows x64](https://github.com/microsoft/onnxruntime/releases/tag/v1.21.0) (`onnxruntime-win-x64-1.21.0.zip`).
- [Node.js 22 Windows x64](https://nodejs.org/dist/latest-v22.x/) (ZIP distribution).
- [Essentia.js 0.1.3](https://www.npmjs.com/package/essentia.js/v/0.1.3). Run `npm pack essentia.js@0.1.3` and extract the tarball.

Run the packager with Python 3.10+ and replace paths as needed.

```sh
python tools/package_windows.py --node deps/node --onnxruntime deps/onnxruntime --essentia deps/package
```

The output is `dist/OniOnBSC_2.4.1_Windows_x64.zip`.

## Publish on GitHub

See [PUBLISHING.md](PUBLISHING.md) for the repository layout, release steps, and component notices. For release history, see [CHANGELOG.md](CHANGELOG.md).

## License

OniOnBSC source code is MIT. See [LICENSE.txt](LICENSE.txt) and [third-party terms](THIRD_PARTY.md).

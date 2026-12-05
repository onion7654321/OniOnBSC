# Third-party software and assets

The repository's MIT license covers OniOnBSC source code. The components below retain their own licenses.

- **DPF**, NanoVG, Pugl, stb, and dr_libs. See the notices under `third_party/`.
- **Lexend** Thin, Regular and SemiBold. SIL Open Font License 1.1. See `Lexend-OFL.txt`.
- **Basic Pitch** by Spotify. Apache-2.0. See `assets/BasicPitch-LICENSE.txt`.
- **Beat This!** by Francesco Foscarin, Jan Schlüter, and Gerhard Widmer, JKU Linz. The ONNX export and subsequent INT8 conversion are described in `assets/beat-alt-readme.md`. See `assets/beat-license.txt`.
- **ONNX Runtime**. MIT plus upstream third-party notices. The Windows packager copies both notices with the runtime DLLs.
- **Essentia.js** 0.1.3 by the Music Technology Group, UPF. AGPL-3.0. The key worker invokes it in a separate local Node.js process. See `assets/essentia/SOURCE.txt` for the upstream tagged source and build scripts. The GitHub source package omits the third-party generated JavaScript and WebAssembly bundles. The Windows packager takes the official npm build as an input and includes the component's license.
- **Node.js**. See the Node.js release license and third-party notices that ship with `node.exe`.
- **Artwork**. The embedded logo and Glass backgrounds come from the supplied designs. The code license does not grant rights in this artwork. Confirm the artwork rights before public redistribution.

- **iCiel Humble Hearts**. Windows Glass UI can use the user-installed font. The font file is not included.

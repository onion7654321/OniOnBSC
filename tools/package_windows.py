"""Make a Windows x64 release ZIP from a locally built VST3 and unpacked dependencies."""
import argparse
from pathlib import Path
import shutil
from tempfile import TemporaryDirectory
from zipfile import ZIP_DEFLATED, ZipFile

ROOT = Path(__file__).resolve().parents[1]


def package(args):
    with TemporaryDirectory() as temp:
        staging = Path(temp)
        bundle = staging / "OniOnBSC.vst3"
        binary = bundle / "Contents/x86_64-win"
        resources = bundle / "Contents/Resources"
        worker = resources / "essentia"
        binary.mkdir(parents=True)
        worker.mkdir(parents=True)
        shutil.copy2(ROOT / "bin/OniOnBSC.vst3/Contents/x86_64-win/OniOnBSC.vst3", binary)
        for name in ("onnxruntime.dll", "onnxruntime_providers_shared.dll"):
            shutil.copy2(args.onnxruntime / "lib" / name, binary)
        shutil.copy2(args.node / "node.exe", worker)
        shutil.copy2(args.node / "LICENSE", worker / "Node-LICENSE.txt")
        for name in ("essentia.js-core.umd.js", "essentia-wasm.umd.js"):
            shutil.copy2(args.essentia / "dist" / name, worker)
        for name in ("key-worker.cjs", "LICENSE", "SOURCE.txt", "AUTHORS.md"):
            shutil.copy2(ROOT / "assets/essentia" / name, worker)
        for name in ("basic-pitch.onnx", "model-beats.onnx"):
            shutil.copy2(ROOT / "assets" / name, resources)

        legal = resources / "legal"
        legal.mkdir()
        for path in ("LICENSE.txt", "THIRD_PARTY.md", "Lexend-OFL.txt",
                     "assets/beat-alt-readme.md", "assets/beat-license.txt",
                     "assets/BasicPitch-LICENSE.txt"):
            shutil.copy2(ROOT / path, legal)
        for relative, filename in {
            "DPF/LICENSE": "DPF-LICENSE.txt",
            "DPF/dgl/src/nanovg/LICENSE.txt": "NanoVG-LICENSE.txt",
            "DPF/dgl/src/pugl-upstream/LICENSES/ISC.txt": "Pugl-ISC.txt",
            "DPF/dgl/src/pugl-upstream/LICENSES/MIT.txt": "Pugl-MIT.txt",
            "DPF/dgl/src/pugl-upstream/LICENSES/0BSD.txt": "Pugl-0BSD.txt",
            "DPF/dgl/src/resources/LICENSE-DejaVuSans.ttf.txt": "DejaVu-LICENSE.txt",
            "dr_libs/LICENSE": "dr_libs-LICENSE.txt",
            "stb/LICENSE": "stb-LICENSE.txt",
        }.items():
            shutil.copy2(ROOT / "third_party" / relative, legal / filename)
        ort_legal = legal / "onnxruntime"
        ort_legal.mkdir()
        for name in ("LICENSE", "ThirdPartyNotices.txt"):
            shutil.copy2(args.onnxruntime / name, ort_legal)
        for name in ("README.md", "CHANGELOG.md"):
            shutil.copy2(ROOT / name, staging)

        args.output.parent.mkdir(parents=True, exist_ok=True)
        with ZipFile(args.output, "w", ZIP_DEFLATED, compresslevel=5) as archive:
            for path in sorted(staging.rglob("*")):
                if path.is_file():
                    archive.write(path, path.relative_to(staging))


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--node", type=Path, required=True, help="Extracted Node.js Windows x64 directory")
    cli.add_argument("--onnxruntime", type=Path, required=True, help="Extracted ONNX Runtime x64 directory")
    cli.add_argument("--essentia", type=Path, required=True, help="Extracted Essentia.js npm package directory")
    cli.add_argument("--output", type=Path, default=ROOT / "dist/OniOnBSC_2.4.1_Windows_x64.zip")
    package(cli.parse_args())

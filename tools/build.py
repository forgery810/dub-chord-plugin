#!/usr/bin/env python3
"""Build, Validate & Package 'Dub Synth.vst3' (DUB-01) for Windows x64."""

import os
import shutil
import struct
import subprocess
import sys
import time
import zipfile
import zlib

PROJECT_DIR    = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC_DIR        = os.path.join(PROJECT_DIR, "src")
TOOLS_DIR      = os.path.join(PROJECT_DIR, "tools")
BUILD_DIR      = os.path.join(PROJECT_DIR, "build")
DOCS_DIR       = os.path.join(PROJECT_DIR, "docs")
LOCAL_ZIG_VENV = os.path.join(PROJECT_DIR, ".zigenv")
SDK_ZIG_PY     = os.path.abspath(os.path.join(PROJECT_DIR, "..", "mpc-plugin-builder-sdk", ".sdk-tools", "zigenv", "Scripts", "python.exe"))

INSTALL_TXT = """Dub Synth (DUB-01) - Windows x64 VST3 Installation
==================================================

1. Copy the "Dub Synth.vst3" folder into your Windows VST3 directory:
     C:\\Program Files\\Common Files\\VST3\\

   (You should end up with:
     C:\\Program Files\\Common Files\\VST3\\Dub Synth.vst3\\Contents\\x86_64-win\\Dub Synth.vst3)

2. Open your DAW:
   - Rescan your VST3 plugins
   - Locate "Dub Synth" (Vendor: Forgery, Category: Synth) in your Instrument list

3. Tips:
   - Right-click or double-click any knob/fader to reset it to default.
   - Hold Shift while dragging for fine adjustment.
   - Left-click "AUDITION CHORD" to preview, or right-click it to latch/hold a chord.
   - Select Preset 6 ("Init Clean") for a completely clean starting patch.
"""


def _venv_python(venv_dir):
    if os.name == "nt":
        return os.path.join(venv_dir, "Scripts", "python.exe")
    return os.path.join(venv_dir, "bin", "python")


def _zig_works(argv):
    try:
        p = subprocess.run(argv + ["version"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        return p.returncode == 0 and p.stdout.strip() != b""
    except OSError:
        return False


def find_zig():
    on_path = shutil.which("zig")
    if on_path and _zig_works([on_path]):
        return [on_path]
    if os.path.isfile(SDK_ZIG_PY) and _zig_works([SDK_ZIG_PY, "-m", "ziglang"]):
        return [SDK_ZIG_PY, "-m", "ziglang"]

    vpy = _venv_python(LOCAL_ZIG_VENV)
    if os.path.isfile(vpy) and _zig_works([vpy, "-m", "ziglang"]):
        return [vpy, "-m", "ziglang"]

    print("zig not found on PATH; bootstrapping local 'ziglang' virtual environment in .zigenv/...")
    if not os.path.isfile(vpy):
        run_cmd([sys.executable, "-m", "venv", LOCAL_ZIG_VENV])
    run_cmd([vpy, "-m", "pip", "install", "--disable-pip-version-check", "ziglang"])
    argv = [vpy, "-m", "ziglang"]
    if not _zig_works(argv):
        raise RuntimeError("Failed to bootstrap ziglang in " + LOCAL_ZIG_VENV)
    return argv


def bmp24_to_png(bmp_path, png_path):
    with open(bmp_path, "rb") as f:
        data = f.read()
    if data[:2] != b"BM":
        return False
    offset = struct.unpack_from("<I", data, 10)[0]
    w, h = struct.unpack_from("<ii", data, 18)
    abs_h = abs(h)
    row_stride = (w * 3 + 3) & ~3
    raw_rows = []
    for y in range(abs_h):
        src_y = (abs_h - 1 - y) if h > 0 else y
        row_off = offset + src_y * row_stride
        rgb = bytearray(w * 3)
        for x in range(w):
            b = data[row_off + x * 3 + 0]
            g = data[row_off + x * 3 + 1]
            r = data[row_off + x * 3 + 2]
            rgb[x * 3 + 0] = r
            rgb[x * 3 + 1] = g
            rgb[x * 3 + 2] = b
        raw_rows.append(b"\x00" + bytes(rgb))

    def chunk(tag, body):
        crc = zlib.crc32(tag + body) & 0xFFFFFFFF
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", w, abs_h, 8, 2, 0, 0, 0)
    idat = zlib.compress(b"".join(raw_rows), 6)
    with open(png_path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", ihdr))
        f.write(chunk(b"IDAT", idat))
        f.write(chunk(b"IEND", b""))
    return True


def run_cmd(argv):
    p = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    out = p.stdout.decode("utf-8", errors="replace")
    if out.strip():
        print(out.rstrip())
    if p.returncode != 0:
        raise RuntimeError(f"Command failed (exit {p.returncode}): {' '.join(argv)}")


def package_release_zip(bundle_dir, vst3_bin, zip_path):
    arc_rel = os.path.relpath(vst3_bin, os.path.dirname(bundle_dir)).replace(os.sep, "/")
    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        zf.write(vst3_bin, arc_rel)
        zf.writestr("INSTALL.txt", INSTALL_TXT.replace("\r\n", "\n").replace("\n", "\r\n"))


def main():
    zig = find_zig()
    os.makedirs(BUILD_DIR, exist_ok=True)

    bundle_dir = os.path.join(BUILD_DIR, "Dub Synth.vst3")
    bin_dir    = os.path.join(bundle_dir, "Contents", "x86_64-win")
    os.makedirs(bin_dir, exist_ok=True)
    vst3_bin   = os.path.join(bin_dir, "Dub Synth.vst3")

    print("[1/5] Compiling VST3 plugin ->", os.path.relpath(vst3_bin, PROJECT_DIR))
    t0 = time.time()
    compile_vst3 = zig + [
        "c++", "-std=c++17", "-O3", "-shared",
        "-target", "x86_64-windows-gnu",
        "-Wall", "-Wextra", "-Wno-pragma-pack",
        "-I" + SRC_DIR,
        "-o", vst3_bin,
        os.path.join(SRC_DIR, "DubSynthFL.cpp"),
        "-lgdi32", "-luser32",
    ]
    run_cmd(compile_vst3)
    print(f"      OK ({os.path.getsize(vst3_bin) // 1024} KB, {time.time() - t0:.1f}s)")

    safety_exe = os.path.join(BUILD_DIR, "test_dsp_safety.exe")
    print("[2/5] Compiling & Running Adversarial DSP Safety Suite ->", os.path.relpath(safety_exe, PROJECT_DIR))
    compile_safety = zig + [
        "c++", "-std=c++17", "-O3",
        "-target", "x86_64-windows-gnu",
        "-Wall", "-Wextra", "-Wno-pragma-pack",
        "-I" + SRC_DIR,
        "-o", safety_exe,
        os.path.join(TOOLS_DIR, "test_dsp_safety.cpp"),
    ]
    run_cmd(compile_safety)
    run_cmd([safety_exe])

    test_exe = os.path.join(BUILD_DIR, "test_vst3.exe")
    print("[3/5] Compiling VST3 Host Validator ->", os.path.relpath(test_exe, PROJECT_DIR))
    compile_test = zig + [
        "c++", "-std=c++17", "-O2",
        "-target", "x86_64-windows-gnu",
        "-Wall", "-Wextra", "-Wno-pragma-pack",
        "-I" + SRC_DIR,
        "-o", test_exe,
        os.path.join(TOOLS_DIR, "test_vst3.cpp"),
        "-lgdi32", "-luser32",
    ]
    run_cmd(compile_test)

    wav_out  = os.path.join(BUILD_DIR, "test_vst3.wav")
    bmp_out  = os.path.join(BUILD_DIR, "gui_preview.bmp")
    png_out  = os.path.join(BUILD_DIR, "gui_preview.png")
    docs_png = os.path.join(DOCS_DIR, "gui_preview.png")

    print("[4/5] Running VST3 Host Verification, Audio Render & GUI Capture...")
    run_cmd([test_exe, vst3_bin, wav_out, bmp_out])

    if os.path.isfile(bmp_out):
        bmp24_to_png(bmp_out, png_out)
        os.remove(bmp_out)
        os.makedirs(DOCS_DIR, exist_ok=True)
        shutil.copyfile(png_out, docs_png)
        print("      Converted GUI preview ->", os.path.relpath(png_out, PROJECT_DIR))
        print("      Updated README image  ->", os.path.relpath(docs_png, PROJECT_DIR))

    zip_out = os.path.join(BUILD_DIR, "Dub-Synth-Windows-x64-VST3.zip")
    print("[5/5] Packaging GitHub Release ZIP ->", os.path.relpath(zip_out, PROJECT_DIR))
    package_release_zip(bundle_dir, vst3_bin, zip_out)

    print("\n" + "=" * 72)
    print("VST3 Build, Verification & Packaging Complete!")
    print("  VST3 Bundle: ", bundle_dir)
    print("  Release ZIP: ", zip_out)
    print("  Test Audio:  ", wav_out)
    print("  GUI Preview: ", png_out)
    print("\nTo install in your DAW:")
    print('  Copy the "Dub Synth.vst3" folder into:')
    print('    C:\\Program Files\\Common Files\\VST3\\')
    print("  Then rescan VST3 plugins in your DAW.")
    print("=" * 72)


if __name__ == "__main__":
    main()

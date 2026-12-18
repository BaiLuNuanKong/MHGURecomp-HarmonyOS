"""Lift MHGU v1.4.0 ExeFS (main + sdk) and build OHOS AArch64 libmhgugame.so."""

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time


EXPECTED_BUILD_ID = bytes.fromhex("fb08f1d20fd1204f")
ALLOWED_NEEDED = {"libmain.so", "libc.so", "libm.so", "libdl.so"}
GEN_CFLAGS = [
    "-fPIC",
    "-O2",
    "-fno-strict-aliasing",
    "-ffp-contract=off",
    "-fno-math-errno",
    "-Wno-return-type",
    "-Wno-unused-label",
    "-Wno-parentheses-equality",
    "-Wno-unused-value",
    "-fvisibility=hidden",
]


def resolve_native_sdk():
    sdk = os.environ.get("DEVECO_SDK_HOME")
    if not sdk and os.environ.get("DEVECO_STUDIO_HOME"):
        sdk = str(Path(os.environ["DEVECO_STUDIO_HOME"]) / "sdk")
    if not sdk:
        raise SystemExit("Set DEVECO_SDK_HOME or DEVECO_STUDIO_HOME before running.")
    native = Path(sdk) / "default/openharmony/native"
    if not (native / "llvm/bin/clang.exe").is_file():
        raise SystemExit(f"Missing OHOS clang under {native}")
    return native


def resolve_python(harmony_root, mhgu_root, explicit):
    if explicit:
        return Path(explicit)
    for venv_py in (
        harmony_root / ".cache/recomp-venv/Scripts/python.exe",
        mhgu_root / "tools/venv/Scripts/python.exe",
    ):
        if venv_py.is_file():
            return venv_py
    return Path(sys.executable)


def validate_exefs(exefs_dir):
    main_nso = exefs_dir / "main"
    sdk_nso = exefs_dir / "sdk"
    if not main_nso.is_file() or not sdk_nso.is_file():
        raise SystemExit(f"Missing exefs/main or exefs/sdk in {exefs_dir}")
    hdr = main_nso.read_bytes()[:0x48]
    if len(hdr) < 0x48 or hdr[:4] != b"NSO0" or hdr[0x40:0x48] != EXPECTED_BUILD_ID:
        raise SystemExit(
            f"{main_nso} is not MHGU v1.4.0 (expected NSO0 with build id {EXPECTED_BUILD_ID.hex().upper()})"
        )
    return main_nso, sdk_nso


def find_libmain(app_dir):
    candidates = [
        app_dir / "entry/.cxx/default/default/debug/arm64-v8a/libmain.so",
        app_dir / "entry/build/default/intermediates/libs/default/arm64-v8a/libmain.so",
    ]
    for c in candidates:
        if c.is_file():
            return c
    raise SystemExit(
        "Missing built libmain.so; build harmonyos/app/ first (e.g. pwsh -NoProfile -File .\\harmonyos\\app\\build.ps1)."
    )


def verify_elf(so_path, llvm_bin, expected_soname=None):
    readobj = llvm_bin / "llvm-readobj.exe"
    nm_exe = llvm_bin / "llvm-nm.exe"
    data = so_path.read_bytes()
    if len(data) < 64 or data[:7] != b"\x7fELF\x02\x01\x01" or data[16:20] != b"\x03\x00\xb7\x00":
        raise SystemExit(f"{so_path} is not an ELF64 little-endian AArch64 shared object")

    dyn = subprocess.run(
        [readobj, "--dynamic-table", str(so_path)],
        capture_output=True, text=True, encoding="utf-8", errors="replace", check=True,
    )
    needed = []
    soname = None
    for line in dyn.stdout.splitlines():
        if "NEEDED" in line and "Shared library:" in line:
            needed.append(line.split("[", 1)[1].split("]", 1)[0])
        elif "SONAME" in line and "Library soname:" in line:
            soname = line.split("[", 1)[1].split("]", 1)[0]

    if expected_soname and soname != expected_soname:
        raise SystemExit(f"{so_path} SONAME={soname!r}, expected {expected_soname!r}")

    nm = subprocess.run(
        [nm_exe, "-D", "--defined-only", str(so_path)],
        capture_output=True, text=True, encoding="utf-8", errors="replace", check=True,
    )
    exports = set()
    for line in nm.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 3:
            exports.add(parts[-1])
    return needed, soname, exports


def run_gen(py_exe, mhgu_root, exefs_dir, gen_dir):
    tools_dir = mhgu_root / "tools"
    sdk_out = gen_dir / "sdk"
    main_out = gen_dir / "main"
    sdk_out.mkdir(parents=True, exist_ok=True)
    main_out.mkdir(parents=True, exist_ok=True)
    hle_syms = mhgu_root / "runtime/hle/hle_symbols.txt"

    t0 = time.monotonic()
    subprocess.run(
        [str(py_exe), "-B", str(tools_dir / "gen.py"), "sdk",
         str(exefs_dir / "sdk"), "0x02400000", str(sdk_out), "--hle", str(hle_syms)],
        cwd=tools_dir, check=True,
    )
    subprocess.run(
        [str(py_exe), "-B", str(tools_dir / "gen.py"), "main",
         str(exefs_dir / "main"), "0x00200000", str(main_out)],
        cwd=tools_dir, check=True,
    )
    return time.monotonic() - t0


def compile_one(clang_exe, sysroot, runtime_dir, src_path, obj_path, extra_defs, min_mtime, force):
    obj_path.parent.mkdir(parents=True, exist_ok=True)
    if not force and obj_path.is_file():
        if obj_path.stat().st_mtime >= max(src_path.stat().st_mtime, min_mtime):
            return False, None

    cmd = [
        str(clang_exe),
        "--target=aarch64-linux-ohos",
        f"--sysroot={sysroot}",
        *GEN_CFLAGS,
        f"-I{runtime_dir}",
        *extra_defs,
        "-c",
        str(src_path),
        "-o",
        str(obj_path),
    ]
    run = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if run.returncode != 0:
        raise RuntimeError(f"Compile failed for {src_path}:\n{run.stderr}{run.stdout}")
    return True, (run.stderr + run.stdout).strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exefs-dir", required=True, help="Directory holding MHGU v1.4.0 exefs/main and exefs/sdk")
    parser.add_argument("--gamelib-id", default="ohos-dev", help="GAMELIB_ID matching libmain.so (default: ohos-dev)")
    parser.add_argument("--python", default=None, help="Python executable with lz4 installed")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4, help="Parallel compile jobs")
    parser.add_argument("--install-to-app", action="store_true",
                        help="Copy stripped libmhgugame.so into harmonyos/app/entry/libs/arm64-v8a/")
    parser.add_argument("--skip-gen", action="store_true", help="Reuse existing harmonyos/.cache/gamelib/generated/{sdk,main}")
    args = parser.parse_args()

    harmony_root = Path(__file__).resolve().parents[1]
    mhgu_root = harmony_root.parent
    app_dir = harmony_root / "app"
    runtime_dir = mhgu_root / "runtime"
    cache_dir = harmony_root / ".cache/gamelib"
    gen_dir = cache_dir / "generated"
    obj_dir = cache_dir / "obj"
    out_dir = harmony_root / "build/ohos/arm64-v8a/gamelib"
    out_dir.mkdir(parents=True, exist_ok=True)
    cache_dir.mkdir(parents=True, exist_ok=True)

    native = resolve_native_sdk()
    llvm_bin = native / "llvm/bin"
    clang_exe = llvm_bin / "clang.exe"
    strip_exe = llvm_bin / "llvm-strip.exe"
    sysroot = native / "sysroot"
    py_exe = resolve_python(harmony_root, mhgu_root, args.python)

    exefs_dir = Path(args.exefs_dir).resolve()
    validate_exefs(exefs_dir)
    libmain_so = find_libmain(app_dir)
    _, libmain_soname, _ = verify_elf(libmain_so, llvm_bin, expected_soname="libmain.so")

    gen_secs = 0.0
    if not args.skip_gen:
        print(f"[gamelib] Lifting NSOs with {py_exe}...")
        gen_secs = run_gen(py_exe, mhgu_root, exefs_dir, gen_dir)
        print(f"[gamelib] Lift complete in {gen_secs:.1f}s")

    sdk_srcs = sorted((gen_dir / "sdk").glob("*.c"))
    main_srcs = sorted((gen_dir / "main").glob("*.c"))
    entry_src = mhgu_root / "tools/gamelib_entry.c"
    if not sdk_srcs or not main_srcs or not entry_src.is_file():
        raise SystemExit("Missing generated C sources or tools/gamelib_entry.c")

    flags_stamp = cache_dir / "flags.id"
    stamp_val = f"{' '.join(GEN_CFLAGS)}|GAMELIB_ID={args.gamelib_id}"
    force_compile = not flags_stamp.is_file() or flags_stamp.read_text(encoding="utf-8") != stamp_val
    hdr_mtime = max(
        (runtime_dir / h).stat().st_mtime
        for h in ("cpu.h", "vfp.h", "neon_rt.h", "gamelib.h")
    )

    tasks = []
    for s in sdk_srcs:
        tasks.append((s, obj_dir / "sdk" / (s.stem + ".o"), []))
    for s in main_srcs:
        tasks.append((s, obj_dir / "main" / (s.stem + ".o"), []))
    tasks.append((entry_src, obj_dir / "gamelib_entry.o", [f'-DGAMELIB_ID="{args.gamelib_id}"']))

    print(f"[gamelib] Compiling {len(tasks)} C files ({len(sdk_srcs)} sdk + {len(main_srcs)} main + entry) with {args.jobs} jobs...")
    t_comp0 = time.monotonic()
    compiled = 0
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futs = [
            pool.submit(compile_one, clang_exe, sysroot, runtime_dir, s, o, defs, hdr_mtime, force_compile)
            for s, o, defs in tasks
        ]
        for fut in as_completed(futs):
            did, _ = fut.result()
            if did:
                compiled += 1
    flags_stamp.write_text(stamp_val, encoding="utf-8")
    comp_secs = time.monotonic() - t_comp0
    print(f"[gamelib] Compiled {compiled}/{len(tasks)} objects in {comp_secs:.1f}s")

    rsp_path = cache_dir / "objs.rsp"
    rsp_path.write_text("\n".join(str(o).replace("\\", "/") for _, o, _ in tasks) + "\n", encoding="utf-8")

    unstripped_so = cache_dir / "libmhgugame.unstripped.so"
    stripped_so = out_dir / "libmhgugame.so"

    t_link0 = time.monotonic()
    link_cmd = [
        str(clang_exe),
        "--target=aarch64-linux-ohos",
        f"--sysroot={sysroot}",
        "-shared",
        "-fuse-ld=lld",
        "-Wl,-soname,libmhgugame.so",
        "-Wl,--no-undefined",
        "-Wl,-z,max-page-size=16384",
        f"-L{libmain_so.parent}",
        "-lmain",
        f"@{rsp_path}",
        "-o",
        str(unstripped_so),
    ]
    subprocess.run(link_cmd, check=True)
    subprocess.run([str(strip_exe), "--strip-debug", "-o", str(stripped_so), str(unstripped_so)], check=True)
    link_secs = time.monotonic() - t_link0

    needed, soname, exports = verify_elf(stripped_so, llvm_bin, expected_soname="libmhgugame.so")
    if "mhgugame_tables" not in exports or "mhgugame_cpu_needs" not in exports:
        raise SystemExit(f"Missing expected exports in {stripped_so}")
    unexpected_needed = set(needed) - ALLOWED_NEEDED
    if unexpected_needed:
        raise SystemExit(f"Unexpected DT_NEEDED in {stripped_so}: {sorted(unexpected_needed)}")

    if args.install_to_app:
        app_libs = app_dir / "entry/libs/arm64-v8a"
        app_libs.mkdir(parents=True, exist_ok=True)
        shutil.copy2(stripped_so, app_libs / "libmhgugame.so")

    summary = {
        "gamelib_id": args.gamelib_id,
        "sdk_c_files": len(sdk_srcs),
        "main_c_files": len(main_srcs),
        "total_objs": len(tasks),
        "compiled_objs": compiled,
        "gen_secs": round(gen_secs, 2),
        "compile_secs": round(comp_secs, 2),
        "link_secs": round(link_secs, 2),
        "unstripped_bytes": unstripped_so.stat().st_size,
        "stripped_bytes": stripped_so.stat().st_size,
        "soname": soname,
        "dt_needed": needed,
        "exports_ok": True,
        "libmain_soname": libmain_soname,
        "installed_to_app": bool(args.install_to_app),
    }
    (cache_dir / "build-summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(f"[gamelib] PASS: {stripped_so} ({stripped_so.stat().st_size} B), DT_NEEDED={needed}, link={link_secs:.1f}s")


if __name__ == "__main__":
    main()

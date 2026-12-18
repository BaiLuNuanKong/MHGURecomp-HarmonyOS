"""Statically audit undefined symbols across the 130 OHOS ARM64 runtime objects."""

from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
import importlib.util
import json
import os
from pathlib import Path
import subprocess

HARMONY = Path(__file__).resolve().parents[1]
CACHE = HARMONY / ".cache/runtime-check"
OBJS_DIR = CACHE / "objs"
LIBS = HARMONY / "build/ohos/arm64-v8a"
SDL3_SO = HARMONY / "probe/entry/build/default/intermediates/cmake/default/obj/arm64-v8a/libSDL3.so"

CATEGORY_META = {
    "imgui_cimgui": {
        "provider": "third_party/cimgui/{cimgui.cpp,imgui/*.cpp,imgui/backends/imgui_impl_vulkan.cpp} (Makefile:238-241)",
        "refs": [
            "runtime/forge_imgui.c:19",
            "runtime/settings_panel.cpp:16",
            "runtime/overlay.cpp:28-29",
            "runtime/binding_view.cpp:478",
        ],
    },
    "enet": {
        "provider": "third_party/enet/{callbacks,compress,host,list,packet,peer,protocol,unix}.c (Makefile:228-235)",
        "refs": ["runtime/net/room.c:246", "runtime/net/roomsrv.c:86-87"],
    },
    "fsr_vulkan": {
        "provider": "third_party/fsr-vulkan/src/* + upstream/ffx-1.1.4/sdk/src/* (Makefile:252-260)",
        "refs": ["runtime/nvn/vulkan/fsr.c:1015-1023"],
    },
    "sgsr2": {
        "provider": "third_party/sgsr2/src/sgsr2_glsl.c (Makefile:271,280)",
        "refs": ["runtime/nvn/vulkan/sgsr2.c:243"],
    },
    "updater_sha256": {
        "provider": "updater/sha256.c (Makefile:221,236)",
        "refs": ["runtime/net/ldn.c:42,732-735"],
    },
    "linker_synthesized": {
        "provider": "lld / crtbegin (ELF section boundary & DSO handle)",
        "refs": [
            "runtime/dispatch.c:32,42",
            "runtime/ipc.c:9,32",
            "C++ static destructors (__dso_handle)",
        ],
    },
    "other_unexpected": {
        "provider": "UNEXPECTED (requires investigation)",
        "refs": [],
    },
}


def load_check_runtime():
    spec = importlib.util.spec_from_file_location("check_runtime", Path(__file__).with_name("check_runtime.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def verify_elf_aarch64(path, expected_type):
    with path.open("rb") as f:
        hdr = f.read(20)
    if hdr[:6] != b"\x7fELF\x02\x01" or hdr[16:20] != expected_type + b"\xb7\x00":
        raise ValueError(f"Not an ELF64 LE AArch64 binary of expected type: {path}")


def verify_archive_aarch64(native, path):
    with path.open("rb") as f:
        magic = f.read(8)
    if magic != b"!<arch>\n":
        raise ValueError(f"Not an ar archive: {path}")
    run = subprocess.run([native / "llvm/bin/llvm-readelf.exe", "-h", path], capture_output=True, text=True, check=True)
    if "Machine:                           AArch64" not in run.stdout:
        raise ValueError(f"Archive does not contain AArch64 objects: {path}")


def ensure_runtime_objects(native):
    cr = load_check_runtime()
    runtime = cr.PROJECT / "runtime"
    sources = sorted(
        {p.relative_to(runtime).as_posix() for p in runtime.rglob("*") if p.suffix in (".c", ".cpp") and p.is_file()}
        - cr.EXCLUDED
    )
    missing = [src for src in sources if not (OBJS_DIR / f"{src}.o").is_file()]
    if missing:
        OBJS_DIR.mkdir(parents=True, exist_ok=True)
        with ThreadPoolExecutor(4) as pool:
            results = list(pool.map(lambda src: cr.check(native, src, OBJS_DIR), missing))
        failed = [r for r in results if r["exit"]]
        if failed:
            raise SystemExit(f"Failed to compile {len(failed)} runtime objects: {failed[0]['source']}")
    objs = []
    for src in sources:
        obj = OBJS_DIR / f"{src}.o"
        verify_elf_aarch64(obj, expected_type=b"\x01\x00")
        objs.append((src, obj))
    return objs


def parse_nm_symbols(nm_exe, args, targets):
    cmd = [nm_exe, "--no-sort", "-P", *args, *targets]
    run = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", check=True)
    for line in run.stdout.splitlines():
        line = line.strip()
        if not line or line.endswith(":"):
            continue
        parts = line.split()
        if len(parts) < 2:
            continue
        sym = parts[0].split("@", 1)[0]
        kind = parts[1]
        yield sym, kind


def scan_runtime_objects(nm_exe, objs):
    defined = set()
    undefined = defaultdict(set)
    weak_undef = set()
    obj_paths = [obj for _, obj in objs]
    path_to_src = {str(obj).replace("\\", "/"): src for src, obj in objs}
    cmd = [nm_exe, "--no-sort", "-A", "-P", *obj_paths]
    run = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace", check=True)
    for line in run.stdout.splitlines():
        line = line.strip()
        if not line:
            continue
        colon = line.find(": ")
        if colon < 0:
            continue
        file_part = line[:colon].replace("\\", "/")
        src = path_to_src.get(file_part)
        if src is None:
            continue
        rest = line[colon + 2 :].split()
        if len(rest) < 2:
            continue
        sym = rest[0].split("@", 1)[0]
        kind = rest[1]
        if kind in ("U", "w", "v"):
            undefined[sym].add(src)
            if kind in ("w", "v"):
                weak_undef.add(sym)
        elif kind.isupper() or kind == "u":
            defined.add(sym)
    return defined, undefined, weak_undef


def demangle_batch(cxxfilt_exe, symbols):
    if not symbols:
        return {}
    run = subprocess.run(
        [cxxfilt_exe],
        input="\n".join(symbols) + "\n",
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=True,
    )
    return dict(zip(symbols, run.stdout.splitlines()))


def find_builtins_archive(native):
    matches = sorted((native / "llvm/lib/clang").glob("*/lib/aarch64-linux-ohos/libclang_rt.builtins.a"))
    if not matches:
        raise FileNotFoundError("Missing libclang_rt.builtins.a for aarch64-linux-ohos")
    return matches[-1]


def categorize_symbol(sym, demangled_name):
    if sym in ("__start_hle_impls", "__stop_hle_impls", "__start_services", "__stop_services", "__dso_handle"):
        return "linker_synthesized"
    if sym.startswith("enet_"):
        return "enet"
    if sym.startswith("ffxVkPortable"):
        return "fsr_vulkan"
    if sym.startswith("sgsr2_glsl_"):
        return "sgsr2"
    if sym.startswith("sha256_"):
        return "updater_sha256"
    if (
        sym == "GImGui"
        or sym.startswith(("ig", "Im"))
        or any(
            tok in demangled_name
            for tok in ("ImGui", "ImFont", "ImDraw", "ImVec", "ImVector", "ImStr", "ImText", "ImNewWrapper")
        )
    ):
        return "imgui_cimgui"
    return "other_unexpected"


def main():
    native = Path(os.environ["DEVECO_SDK_HOME"]) / "default/openharmony/native"
    nm_exe = native / "llvm/bin/llvm-nm.exe"
    cxxfilt_exe = native / "llvm/bin/llvm-cxxfilt.exe"

    objs = ensure_runtime_objects(native)
    rt_defined, rt_undef, weak_undef = scan_runtime_objects(nm_exe, objs)

    sysroot_lib = native / "sysroot/usr/lib/aarch64-linux-ohos"
    llvm_lib = native / "llvm/lib/aarch64-linux-ohos"

    musl_stubs = {}
    for stub_name in ("libm.a", "libdl.a", "libpthread.a", "librt.a"):
        p = sysroot_lib / stub_name
        musl_stubs[stub_name] = p.stat().st_size if p.is_file() else None

    providers = [
        ("runtime_objs", [], []),
        ("deps_zstd", [LIBS / "zstd-1.5.7/lib/libzstd.a"], []),
        (
            "deps_ffmpeg",
            [
                LIBS / "ffmpeg-9.0.2/lib/libavformat.a",
                LIBS / "ffmpeg-9.0.2/lib/libavcodec.a",
                LIBS / "ffmpeg-9.0.2/lib/libavutil.a",
            ],
            [],
        ),
        ("deps_shaderc", [LIBS / "shaderc-2026.4/lib/libshaderc_combined.a"], []),
        ("deps_sdl3", [], [SDL3_SO]),
        ("ohos_sdk", [], [sysroot_lib / "libc.so", sysroot_lib / "libz.so", sysroot_lib / "libvulkan.so"]),
        (
            "clang_cxx_rt",
            [
                llvm_lib / "libc++_static.a",
                llvm_lib / "libc++abi.a",
                find_builtins_archive(native),
                llvm_lib / "libunwind.a",
            ],
            [],
        ),
    ]

    bucket_symbols = {"runtime_objs": rt_defined}
    for name, archives, sos in providers[1:]:
        syms = set()
        for a in archives:
            if not a.is_file():
                raise FileNotFoundError(f"Missing archive: {a}")
            verify_archive_aarch64(native, a)
            for sym, kind in parse_nm_symbols(nm_exe, ["-g", "--defined-only"], [a]):
                if kind.isupper() or kind == "u":
                    syms.add(sym)
        for so in sos:
            if not so.is_file():
                raise FileNotFoundError(f"Missing shared object: {so}")
            verify_elf_aarch64(so, expected_type=b"\x03\x00")
            for sym, kind in parse_nm_symbols(nm_exe, ["-D", "--defined-only"], [so]):
                if kind.isupper() or kind == "u":
                    syms.add(sym)
        bucket_symbols[name] = syms

    remaining = set(rt_undef.keys())
    bucket_stats = {}
    for name, _, _ in providers:
        matched = remaining & bucket_symbols[name]
        remaining -= matched
        bucket_stats[name] = {
            "exported_count": len(bucket_symbols[name]),
            "resolved_count": len(matched),
        }

    unresolved_sorted = sorted(remaining)
    demangled = demangle_batch(cxxfilt_exe, unresolved_sorted)
    cat_counts = Counter()
    unresolved_entries = []
    for sym in unresolved_sorted:
        dm = demangled.get(sym, sym)
        cat = categorize_symbol(sym, dm)
        cat_counts[cat] += 1
        unresolved_entries.append(
            {
                "symbol": sym,
                "demangled": dm,
                "category": cat,
                "weak": sym in weak_undef,
                "referenced_by": sorted(rt_undef[sym]),
            }
        )

    categories_summary = {
        cat: {"count": cat_counts[cat], **CATEGORY_META[cat]}
        for cat in CATEGORY_META
        if cat_counts[cat] > 0
    }

    report = {
        "object_count": len(objs),
        "total_unique_undefined": len(rt_undef),
        "ohos_musl_empty_stubs": musl_stubs,
        "resolved_by_bucket": bucket_stats,
        "unresolved_count": len(unresolved_entries),
        "unresolved_by_category": categories_summary,
        "unresolved": unresolved_entries,
    }
    CACHE.mkdir(parents=True, exist_ok=True)
    report_path = CACHE / "symbols.json"
    report_path.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    print(f"Objects: {len(objs)}, Total unique undefined: {len(rt_undef)}, Unresolved: {len(unresolved_entries)}")
    for name, _, _ in providers:
        st = bucket_stats[name]
        print(f"  {name}: resolved {st['resolved_count']} (provider exports {st['exported_count']})")
    print("Unresolved by category:")
    for cat, info in categories_summary.items():
        print(f"  {cat}: {info['count']} -> {info['provider']}")
    print(f"Report: {report_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

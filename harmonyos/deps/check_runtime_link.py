"""Compile in-repo third-party/helper sources and dry-run link the OHOS ARM64 runtime."""

from concurrent.futures import ThreadPoolExecutor
import importlib.util
import json
import os
from pathlib import Path
import subprocess

HARMONY = Path(__file__).resolve().parents[1]
PROJECT = Path(__file__).resolve().parents[2]
CACHE = HARMONY / ".cache/runtime-check"
RT_OBJS_DIR = CACHE / "objs"
TP_OBJS_DIR = CACHE / "third_party_objs"
LIBS = HARMONY / "build/ohos/arm64-v8a"
SDL3_SO = HARMONY / "probe/entry/build/default/intermediates/cmake/default/obj/arm64-v8a/libSDL3.so"
OUT_SO = CACHE / "libmhgu_runtime_check.so"

IMGUI = "third_party/cimgui"
ENET = "third_party/enet"
FSR = "third_party/fsr-vulkan"
FFX = f"{FSR}/upstream/ffx-1.1.4/sdk"
SGSR2 = "third_party/sgsr2"


def load_sibling(name):
    spec = importlib.util.spec_from_file_location(name, Path(__file__).with_name(f"{name}.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def third_party_specs():
    specs = []
    # 1. Dear ImGui + cimgui (Makefile:238-245, 414-416)
    imgui_srcs = [
        f"{IMGUI}/cimgui.cpp",
        f"{IMGUI}/imgui/imgui.cpp",
        f"{IMGUI}/imgui/imgui_draw.cpp",
        f"{IMGUI}/imgui/imgui_tables.cpp",
        f"{IMGUI}/imgui/imgui_widgets.cpp",
        f"{IMGUI}/imgui/imgui_demo.cpp",
        f"{IMGUI}/imgui/backends/imgui_impl_vulkan.cpp",
    ]
    imgui_flags = [
        "-std=c++17", "-O2", "-fPIC", "-w", "-fvisibility=hidden", "-DCIMGUI_NO_EXPORT",
        f"-I{IMGUI}", f"-I{IMGUI}/imgui",
    ]
    for s in imgui_srcs:
        specs.append(("imgui_cimgui", s, imgui_flags))

    # 2. ENet 1.3.18 (Makefile:228-235)
    enet_srcs = [f"{ENET}/{n}.c" for n in ("callbacks", "compress", "host", "list", "packet", "peer", "protocol", "unix")]
    enet_flags = [
        "-O2", "-fPIC", "-w", f"-I{ENET}/include",
        "-DHAS_FCNTL", "-DHAS_POLL", "-DHAS_GETADDRINFO", "-DHAS_GETNAMEINFO",
        "-DHAS_INET_PTON", "-DHAS_INET_NTOP", "-DHAS_MSGHDR_FLAGS", "-DHAS_SOCKLEN_T",
    ]
    for s in enet_srcs:
        specs.append(("enet", s, enet_flags))

    # 3. FSR 3.1.4 portable (Makefile:252-267, 454-462)
    fsr_common = [
        "-O2", "-fPIC", "-w", "-DFFX_VK_PORTABLE_HAS_FSR3_UPSCALER=1",
        "-DFFX_FSR3UPSCALER=1", "-DDISABLE_FFX_DEBUG_BREAK=1",
        f"-I{LIBS / 'shaderc-2026.4/include'}",
        f"-I{FSR}/include", f"-I{FFX}/include", f"-I{FFX}/src/shared",
        f"-I{FFX}/src/components", f"-I{FFX}/src/backends/shared",
        f"-I{FFX}/src/backends/shared/blob_accessors",
    ]
    fsr_c_srcs = [f"{FSR}/src/ffx_vk_portable.c", f"{FSR}/src/ffx_fsr3_glsl.c"]
    for s in fsr_c_srcs:
        extra = [
            f'-DFFX_GPU_DIR="{FFX}/include/FidelityFX/gpu"',
            f'-DFFX_PASS_DIR="{FFX}/src/backends/vk/shaders/fsr3upscaler"',
        ] if s.endswith("ffx_fsr3_glsl.c") else []
        specs.append(("fsr_vulkan", s, ["-std=c11", *fsr_common, *extra]))

    fsr_cxx_srcs = [
        f"{FSR}/src/ffx_vk_fsr3_portable.cpp",
        f"{FSR}/src/ffx_fsr3_shaderblobs.cpp",
        f"{FFX}/src/shared/ffx_assert.cpp",
        f"{FFX}/src/shared/ffx_message.cpp",
        f"{FFX}/src/shared/ffx_object_management.cpp",
        f"{FFX}/src/shared/ffx_breadcrumbs_list.cpp",
        f"{FFX}/src/components/fsr3upscaler/ffx_fsr3upscaler.cpp",
        f"{FFX}/src/backends/vk/ffx_vk.cpp",
        f"{FFX}/src/backends/shared/ffx_shader_blobs.cpp",
    ]
    for s in fsr_cxx_srcs:
        specs.append(("fsr_vulkan", s, ["-std=c++17", *fsr_common, "-include", f"{FSR}/src/ffx_1_1_4_portability.hpp"]))

    # 4. SGSR 2 GLSL (Makefile:271-272, 450-452)
    specs.append(("sgsr2", f"{SGSR2}/src/sgsr2_glsl.c", ["-std=c11", "-O2", "-fPIC", f'-DSGSR2_GLSL_DIR="{SGSR2}/glsl"']))

    # 5. updater/sha256.c (Makefile:221, 473-475)
    specs.append(("updater_sha256", "updater/sha256.c", ["-O2", "-fPIC", "-Wall", '-DMHGU_VERSION="ohos-check"']))

    return specs


def compile_one(native, group, src, flags, verify_fn):
    compiler = "clang++.exe" if src.endswith(".cpp") else "clang.exe"
    obj = TP_OBJS_DIR / f"{src}.o"
    obj.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        native / "llvm/bin" / compiler,
        "--target=aarch64-linux-ohos",
        f"--sysroot={native / 'sysroot'}",
        "-fno-color-diagnostics",
        *flags,
        "-c",
        src,
        "-o",
        obj,
    ]
    run = subprocess.run(
        cmd,
        cwd=PROJECT,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        env=dict(os.environ, TMP=str(TP_OBJS_DIR), TEMP=str(TP_OBJS_DIR)),
    )
    if run.returncode == 0:
        verify_fn(obj, expected_type=b"\x01\x00")
    return {"group": group, "source": src, "obj": obj, "exit": run.returncode, "diagnostics": run.stderr + run.stdout}


def inspect_output_so(native, so_path):
    readobj = native / "llvm/bin/llvm-readobj.exe"
    nm_exe = native / "llvm/bin/llvm-nm.exe"
    sym_mod = load_sibling("check_runtime_symbols")

    sym_mod.verify_elf_aarch64(so_path, expected_type=b"\x03\x00")

    dyn_run = subprocess.run([readobj, "--needed-libs", "--sections", so_path], capture_output=True, text=True, check=True)
    needed_libs = []
    in_needed = False
    sections = {}
    cur_sec = None
    for line in dyn_run.stdout.splitlines():
        s = line.strip()
        if s == "NeededLibraries [":
            in_needed = True
            continue
        if in_needed:
            if s == "]":
                in_needed = False
            else:
                needed_libs.append(s)
        if s.startswith("Name: "):
            cur_sec = s.split("Name: ", 1)[1].split(" ")[0]
        elif cur_sec and s.startswith("Size: "):
            sections[cur_sec] = int(s.split("Size: ", 1)[1])

    # Dynamic undefined symbols & defined dynamic symbols
    dyn_undef = [(sym, kind) for sym, kind in sym_mod.parse_nm_symbols(nm_exe, ["-D", "--undefined-only"], [so_path])]
    dyn_defined = {sym for sym, _ in sym_mod.parse_nm_symbols(nm_exe, ["-D", "--defined-only"], [so_path])}
    all_defined = {sym for sym, _ in sym_mod.parse_nm_symbols(nm_exe, ["--defined-only"], [so_path])}

    sysroot_lib = native / "sysroot/usr/lib/aarch64-linux-ohos"
    provider_map = {}
    for lib_name, lib_path in [
        ("libSDL3.so", SDL3_SO),
        ("libhilog_ndk.z.so", sysroot_lib / "libhilog_ndk.z.so"),
        ("libohgame_controller.z.so", sysroot_lib / "libohgame_controller.z.so"),
        ("libvulkan.so", sysroot_lib / "libvulkan.so"),
        ("libz.so", sysroot_lib / "libz.so"),
        ("libc.so", sysroot_lib / "libc.so"),
    ]:
        sym_mod.verify_elf_aarch64(lib_path, expected_type=b"\x03\x00")
        provider_map[lib_name] = {sym for sym, _ in sym_mod.parse_nm_symbols(nm_exe, ["-D", "--defined-only"], [lib_path])}

    unaccounted_strong = []
    unaccounted_weak = []
    undef_by_provider = {k: 0 for k in provider_map}
    for sym, kind in dyn_undef:
        matched = False
        for lib_name, syms in provider_map.items():
            if sym in syms:
                undef_by_provider[lib_name] += 1
                matched = True
                break
        if not matched:
            if kind in ("w", "v"):
                unaccounted_weak.append(sym)
            else:
                unaccounted_strong.append(sym)

    return {
        "size_bytes": so_path.stat().st_size,
        "dt_needed": needed_libs,
        "custom_sections": {
            "hle_impls": sections.get("hle_impls", 0),
            "services": sections.get("services", 0),
        },
        "linker_symbols_resolved": {
            sym: (sym in all_defined)
            for sym in ("__start_hle_impls", "__stop_hle_impls", "__start_services", "__stop_services")
        },
        "entry_symbols": {
            "main_defined_global": "main" in all_defined,
            "main_defined_dynamic": "main" in dyn_defined,
            "SDL_main_defined": "SDL_main" in all_defined,
            "SDL_main_defined_dynamic": "SDL_main" in dyn_defined,
        },
        "dynamic_defined_count": len(dyn_defined),
        "dynamic_undef_total": len(dyn_undef),
        "dynamic_undef_by_provider": undef_by_provider,
        "unaccounted_strong_undef": sorted(unaccounted_strong),
        "unaccounted_weak_undef": sorted(unaccounted_weak),
    }


def main():
    native = Path(os.environ["DEVECO_SDK_HOME"]) / "default/openharmony/native"
    sym_mod = load_sibling("check_runtime_symbols")

    # Invalidate cached runtime .o files if any runtime source or header was modified.
    runtime_root = PROJECT / "runtime"
    if RT_OBJS_DIR.is_dir():
        newest_hdr = max((p.stat().st_mtime for p in runtime_root.rglob("*.h")), default=0.0)
        for obj in RT_OBJS_DIR.rglob("*.o"):
            rel = obj.relative_to(RT_OBJS_DIR).as_posix()[:-2]
            src = runtime_root / rel
            if not src.is_file() or max(src.stat().st_mtime, newest_hdr) > obj.stat().st_mtime:
                obj.unlink()

    rt_objs = sym_mod.ensure_runtime_objects(native)
    TP_OBJS_DIR.mkdir(parents=True, exist_ok=True)
    specs = third_party_specs()
    with ThreadPoolExecutor(4) as pool:
        tp_results = list(pool.map(lambda sp: compile_one(native, *sp, sym_mod.verify_elf_aarch64), specs))

    failed = [r for r in tp_results if r["exit"]]
    if failed:
        for r in failed:
            print(f"FAILED {r['source']}:\n{r['diagnostics']}")
        return 1

    warnings = []
    for r in tp_results:
        for line in r["diagnostics"].splitlines():
            if "warning:" in line:
                warnings.append({"source": r["source"], "line": line})

    all_objs = [obj for _, obj in rt_objs] + [r["obj"] for r in tp_results]
    static_libs = [
        LIBS / "zstd-1.5.7/lib/libzstd.a",
        LIBS / "ffmpeg-9.0.2/lib/libavformat.a",
        LIBS / "ffmpeg-9.0.2/lib/libavcodec.a",
        LIBS / "ffmpeg-9.0.2/lib/libavutil.a",
        LIBS / "shaderc-2026.4/lib/libshaderc_combined.a",
    ]

    link_cmd = [
        native / "llvm/bin/clang++.exe",
        "--target=aarch64-linux-ohos",
        f"--sysroot={native / 'sysroot'}",
        "-shared",
        "-fuse-ld=lld",
        "-Wl,-soname,libmhgu_runtime_check.so",
        "-Wl,--no-undefined",
        "-Wl,-z,max-page-size=16384",
        "-Wl,--exclude-libs,ALL",
        "-o",
        OUT_SO,
        *all_objs,
        *static_libs,
        SDL3_SO,
        "-lhilog_ndk.z",
        "-lohgame_controller.z",
        "-lvulkan",
        "-lz",
        "-static-libstdc++",
    ]
    link_run = subprocess.run(link_cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if link_run.returncode != 0:
        print("LINK FAILED:\n" + link_run.stderr + link_run.stdout)
        return 1

    so_info = inspect_output_so(native, OUT_SO)
    group_counts = {}
    for r in tp_results:
        group_counts[r["group"]] = group_counts.get(r["group"], 0) + 1

    report = {
        "runtime_object_count": len(rt_objs),
        "third_party_object_count": len(tp_results),
        "third_party_by_group": group_counts,
        "total_object_count": len(all_objs),
        "third_party_warnings": warnings,
        "output_so": str(OUT_SO.relative_to(ROOT)).replace("\\", "/"),
        **so_info,
    }
    report_path = CACHE / "link-results.json"
    report_path.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    print(
        f"Linked {so_info['size_bytes']} bytes ({len(rt_objs)} runtime + {len(tp_results)} third-party = {len(all_objs)} objs)"
    )
    print(f"DT_NEEDED: {', '.join(so_info['dt_needed'])}")
    print(f"Sections: hle_impls={so_info['custom_sections']['hle_impls']}B, services={so_info['custom_sections']['services']}B")
    print(
        f"Dynamic undef: {so_info['dynamic_undef_total']} "
        f"(unaccounted strong: {len(so_info['unaccounted_strong_undef'])}, "
        f"weak: {len(so_info['unaccounted_weak_undef'])}); "
        f"dyn_exports={so_info['dynamic_defined_count']}, "
        f"main_global={so_info['entry_symbols']['main_defined_global']}, "
        f"SDL_main={so_info['entry_symbols']['SDL_main_defined']}"
    )
    print(f"Report: {report_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

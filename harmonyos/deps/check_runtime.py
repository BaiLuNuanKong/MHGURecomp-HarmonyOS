"""Compile upstream runtime translation units independently for OHOS, without linking."""

from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import subprocess
import tempfile

HARMONY = Path(__file__).resolve().parents[1]
PROJECT = Path(__file__).resolve().parents[2]
CACHE = HARMONY / ".cache/runtime-check"
LIBS = HARMONY / "build/ohos/arm64-v8a"
HEADERS = [
    HARMONY / "probe/.cache/SDL/include/SDL3/SDL.h",
    LIBS / "zstd-1.5.7/include/zstd.h",
    LIBS / "shaderc-2026.4/include/shaderc/shaderc.h",
    LIBS / "ffmpeg-9.0.2/include/libavformat/avformat.h",
]
# Keep the shared POSIX implementation. Skip glibc, desktop SDL selection,
# Windows, Android app glue and Android's custom Vulkan driver loader.
EXCLUDED = {"platform/linux_glibc.c", "platform/linux_sdl.c", "platform/windows.c",
            "platform/android.c", "nvn/vulkan/ns_dlopen.cpp"}


def flags(src):
    if src.startswith("net/ryusrv/"):
        return ["-std=c++20", "-Iruntime/net/ryusrv/shim", "-Iruntime/net/ryusrv"]
    if src == "nvn/vulkan/vma.cpp":
        return ["-Ithird_party/vk_mem_alloc"]
    opts = ["-Iruntime", "-Ithird_party/cimgui", f"-I{HEADERS[0].parents[1]}",
            f"-I{HEADERS[1].parent}", f"-I{HEADERS[2].parents[1]}"]
    if src.endswith(".cpp"):
        opts += ["-std=c++17", "-fvisibility=hidden", "-DCIMGUI_NO_EXPORT",
                 "-Ithird_party/cimgui/imgui"]
    else:
        opts += ["-std=gnu11", "-fno-strict-aliasing", "-Wno-unused-function",
                 "-Ithird_party/vk_mem_alloc", "-Ithird_party/enet/include",
                 "-Ithird_party/sgsr2/src", "-Ithird_party/fsr-vulkan/include"]
    if src == "hle/movie.c":
        opts.append(f"-I{HEADERS[3].parents[1]}")
    if src == "forge_imgui.c":
        opts += ["-DCIMGUI_NO_EXPORT", "-Wno-unused-variable"]
    # Diagnostic stamps only. No release, game library or shader cache is produced.
    stamp = {"main.c": "MHGU_VERSION", "settings_panel.cpp": "MHGU_VERSION",
             "gamelib.c": "GAMELIB_ID", "nvn/vulkan/exec.c": "SHADER_ID"}.get(src)
    if stamp:
        opts.append(f'-D{stamp}="ohos-check"')
    return opts


def check(native, src, work):
    compiler = "clang++.exe" if src.endswith(".cpp") else "clang.exe"
    obj = work / (src + ".o")
    obj.parent.mkdir(parents=True, exist_ok=True)
    cmd = [native / "llvm/bin" / compiler, "--target=aarch64-linux-ohos",
           f"--sysroot={native / 'sysroot'}", "-O2", "-fPIC", "-Wall",
           "-fno-color-diagnostics", *flags(src), "-c", "runtime/" + src, "-o", obj]
    run = subprocess.run(cmd, cwd=PROJECT, capture_output=True, text=True, encoding="utf-8",
                         errors="replace", env=dict(os.environ, TMP=str(work), TEMP=str(work)))
    if run.returncode == 0:
        with obj.open("rb") as f:
            header = f.read(20)
        # ELF64 little-endian, ET_REL, EM_AARCH64.
        if header[:6] != b"\x7fELF\x02\x01" or header[16:20] != b"\x01\x00\xb7\x00":
            raise ValueError(f"Invalid AArch64 object for {src}")
    return {"source": src, "exit": run.returncode, "diagnostics": run.stderr + run.stdout}


def main():
    native = Path(os.environ["DEVECO_SDK_HOME"]) / "default/openharmony/native"
    for path in [*HEADERS, native / "sysroot/usr/include/vulkan/vulkan.h"]:
        if not path.is_file():
            raise SystemExit(f"Missing prerequisite: {path}")
    runtime = PROJECT / "runtime"
    sources = {p.relative_to(runtime).as_posix() for p in runtime.rglob("*")
               if p.suffix in (".c", ".cpp") and p.is_file()}
    if not EXCLUDED < sources or not {"main.c", "platform/linux.c"} <= sources:
        raise SystemExit("Unexpected runtime tree. Check the source selection.")
    CACHE.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=CACHE) as work, ThreadPoolExecutor(4) as pool:
        results = list(pool.map(lambda src: check(native, src, Path(work)), sorted(sources - EXCLUDED)))
    report = CACHE / "results.json"
    report.write_text(json.dumps(results, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    failed = [r for r in results if r["exit"]]
    print(f"{len(results) - len(failed)}/{len(results)} AArch64 objects, "
          f"{len(failed)} failed, {len(EXCLUDED)} excluded. Report: {report}")
    for row in results:
        for line in row["diagnostics"].splitlines():
            if line.startswith("runtime/") and "warning:" in line:
                print(line)
    for row in failed:
        lines = row["diagnostics"].splitlines()
        first = next((s for s in lines if "error:" in s), lines[0] if lines else "no diagnostic")
        print(f"{row['source']}: {first}")
    return int(bool(failed))


if __name__ == "__main__":
    raise SystemExit(main())

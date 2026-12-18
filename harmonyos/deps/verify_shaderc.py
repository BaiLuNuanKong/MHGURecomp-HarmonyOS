"""Verify the OHOS shaderc archive using the runtime's actual C imports."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile


HARMONY = Path(__file__).resolve().parents[1]
ROOT = Path(__file__).resolve().parents[2]
CACHE = HARMONY / ".cache/shaderc"
OUT = HARMONY / "build/ohos/arm64-v8a/shaderc-2026.4"


def verify(prefix, work):
    native = Path(os.environ["DEVECO_SDK_HOME"]) / "default/openharmony/native"
    tools = native / "llvm/bin"
    readobj = tools / "llvm-readobj.exe"
    nm = tools / "llvm-nm.exe"
    lib = prefix / "lib/libshaderc_combined.a"
    members = subprocess.check_output([tools / "llvm-ar.exe", "t", lib]).splitlines()
    headers = subprocess.check_output([readobj, "--file-headers", lib])
    if not members or headers.count(b"Machine: EM_AARCH64") != len(members):
        raise SystemExit(f"Invalid AArch64 archive: {lib}")

    project = ROOT
    target = ["--target=aarch64-linux-ohos", f"--sysroot={native / 'sysroot'}"]
    cc = [tools / "clang.exe", *target, "-std=gnu11", "-O2", "-fPIC",
          "-I", prefix / "include", "-c"]
    obj = work / "shaders.o"
    subprocess.run([*cc, "-I", project / "third_party/vk_mem_alloc", "-I", project / "runtime",
                    project / "runtime/nvn/vulkan/shaders.c", "-o", obj], check=True)
    imports = subprocess.check_output([nm, "-u", "-j", obj], text=True).splitlines()
    api = sorted(s for s in imports if s.startswith("shaderc_"))
    if len(api) < 14:
        raise SystemExit(f"Expected at least 14 shaderc imports, found {api}")

    # Keep strong typed references to every shaderc import, excluding unrelated runtime symbols.
    source = work / "check.c"
    source.write_text("#include <shaderc/shaderc.h>\n" +
                      "".join(f"__typeof__(&{s}) const ref_{s} = &{s};\n" for s in api),
                      encoding="ascii")
    check = work / "check.o"
    subprocess.run([*cc, source, "-o", check], check=True)
    so = work / "libshaderc_check.so"
    subprocess.run([tools / "clang++.exe", *target, "-shared", "-static-libstdc++", "-pthread",
                    "-Wl,--no-undefined", "-Wl,--exclude-libs,ALL", check, lib, "-o", so],
                   check=True)
    info = subprocess.check_output([readobj, "--file-headers", "--needed-libs", so], text=True)
    exports = subprocess.check_output([nm, "-D", "--defined-only", "-j", so], text=True).splitlines()
    if "Machine: EM_AARCH64" not in info or any(x in info for x in ("libshaderc_shared.so",
            "libshaderc.so", "libc++_shared.so", "libglslang.so", "libSPIRV-Tools.so")):
        raise SystemExit(f"Unexpected dynamic dependency or architecture: {info}")
    if not all(f"ref_{s}" in exports for s in api):
        raise SystemExit("Missing shaderc references in linked library")
    print(f"PASS: {len(members)} AArch64 objects, {len(api)} shaderc imports linked statically")


if __name__ == "__main__":
    CACHE.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=CACHE) as folder:
        os.environ["TEMP"] = os.environ["TMP"] = folder
        verify(Path(sys.argv[1]) if len(sys.argv) > 1 else OUT, Path(folder))

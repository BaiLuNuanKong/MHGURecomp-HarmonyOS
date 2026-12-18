"""Check the OHOS archives against the actual movie.c imports without running them."""

import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


HARMONY = Path(__file__).resolve().parents[1]
ROOT = Path(__file__).resolve().parents[2]
CACHE = HARMONY / ".cache/ffmpeg"
OUT = HARMONY / "build/ohos/arm64-v8a/ffmpeg-9.0.2"
LIBS = ("avformat", "avcodec", "avutil")


def verify(prefix, work):
    sdk = Path(os.environ["DEVECO_SDK_HOME"]) / "default/openharmony/native"
    tools = sdk / "llvm/bin"
    clang = [tools / "clang.exe", "--target=aarch64-linux-ohos", f"--sysroot={sdk / 'sysroot'}",
             "-fPIC", "-O2", "-I", prefix / "include"]
    libs = [prefix / f"lib/lib{name}.a" for name in LIBS]
    for lib in libs:
        count = len(subprocess.check_output([tools / "llvm-ar.exe", "t", lib]).splitlines())
        headers = subprocess.check_output([tools / "llvm-readobj.exe", "--file-headers", lib])
        if not count or headers.count(b"Machine: EM_AARCH64") != count:
            raise SystemExit(f"Invalid AArch64 archive: {lib}")
        print(f"{lib.name}: {count} AArch64 objects")

    movie = ROOT / "runtime/hle/movie.c"
    obj = work / "movie.o"
    subprocess.run([*clang, "-std=gnu11", "-c", movie, "-o", obj], check=True)
    imports = subprocess.check_output([tools / "llvm-nm.exe", "-u", "-j", obj], text=True)
    api = sorted(s for s in imports.splitlines() if re.fullmatch(r"av[a-z]*_\w+", s))
    if len(api) < 20:
        raise SystemExit(f"Expected at least 20 FFmpeg imports, found {api}")

    # Strong references keep each imported function live without linking the game runtime.
    source = work / "ffmpeg_link_check.c"
    source.write_text("#include <libavformat/avformat.h>\n#include <libavcodec/avcodec.h>\n" +
                      "".join(f"__typeof__(&{s}) const ref_{s} = &{s};\n" for s in api),
                      encoding="ascii")
    so = work / "libffmpeg_check.so"
    subprocess.run([*clang, "-shared", "-Wl,--no-undefined", "-Wl,--exclude-libs,ALL",
                    source, *libs, "-lm", "-o", so], check=True)
    info = subprocess.check_output([tools / "llvm-readobj.exe", "--file-headers",
                                    "--needed-libs", so], text=True)
    if "Machine: EM_AARCH64" not in info or any(f"lib{x}.so" in info for x in LIBS):
        raise SystemExit(f"Unexpected link result: {info}")
    print(f"PASS: {len(api)} FFmpeg imports linked statically into {so.name}")


if __name__ == "__main__":
    CACHE.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=CACHE) as folder:
        os.environ["TEMP"] = os.environ["TMP"] = folder
        verify(Path(sys.argv[1]) if len(sys.argv) > 1 else OUT, Path(folder))

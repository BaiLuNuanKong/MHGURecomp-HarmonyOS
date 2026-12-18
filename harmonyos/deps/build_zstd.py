"""Build and link-check the pinned OHOS arm64 zstd archive on Windows."""

import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


HERE = Path(__file__).resolve().parent
CACHE = HERE.parent / ".cache" / "zstd"
NAME = "zstd-1.5.7"
SHA256 = "eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3"
URL = f"https://github.com/facebook/zstd/releases/download/v1.5.7/{NAME}.tar.gz"
OUT = HERE.parent / "build" / "ohos" / "arm64-v8a" / NAME


def run(*args):
    subprocess.run(args, check=True)


def sources(work):
    archive = CACHE / f"{NAME}.tar.gz"
    package = archive
    if not package.exists():
        package = work / archive.name
        run("curl.exe", "--fail", "--location", "--proto", "=https", "--retry", "2",
            "--connect-timeout", "15", "--max-time", "120", "-o", package, URL)
    if hashlib.sha256(package.read_bytes()).hexdigest() != SHA256:
        raise SystemExit(f"SHA-256 mismatch: {package}")
    if package != archive:
        package.replace(archive)
    run("tar.exe", "-xf", archive, "-C", work, f"{NAME}/lib", f"{NAME}/LICENSE")
    return work / NAME


def build(native, work):
    tools = native / "llvm/bin"
    clang = [tools / "clang.exe", "--target=aarch64-linux-ohos",
             f"--sysroot={native / 'sysroot'}", "-O2", "-fPIC"]
    src = sources(work)
    objects = []
    # Match the bundled build in Makefile.
    for group in ("common", "compress", "decompress"):
        for file in sorted((src / "lib" / group).glob("*.c")):
            obj = work / (file.stem + ".o")
            run(*clang, "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0",
                "-DZSTD_NO_TRACE", "-DXXH_NAMESPACE=ZSTD_", "-c", file, "-o", obj)
            objects.append(obj)
    if len(set(objects)) != 26:
        raise SystemExit("Expected 26 distinct zstd 1.5.7 objects")
    library = work / "libzstd.a"
    run(tools / "llvm-ar.exe", "rcs", library, *objects)
    check = work / "libzstd_check.so"
    run(*clang, "-shared", "-Wl,--no-undefined", "-I", src / "lib",
        HERE / "zstd_link_check.c", library, "-o", check)
    readobj = tools / "llvm-readobj.exe"
    headers = subprocess.check_output([readobj, "--file-headers", library, check])
    if headers.count(b"Machine: EM_AARCH64") != len(objects) + 1:
        raise SystemExit("Unexpected ARM64 object count")
    if b"libzstd.so" in subprocess.check_output([readobj, "--needed-libs", check]):
        raise SystemExit("Unexpected dynamic zstd dependency")

    (OUT / "lib").mkdir(parents=True, exist_ok=True)
    (OUT / "include").mkdir(exist_ok=True)
    for header in ("zstd.h", "zstd_errors.h"):
        shutil.copyfile(src / "lib" / header, OUT / "include" / header)
    shutil.copyfile(src / "LICENSE", OUT / "LICENSE")
    check.replace(CACHE / check.name)
    library.replace(OUT / "lib" / library.name)
    print(f"PASS: {len(objects)} ARM64 objects, static zstd link verified in {OUT}")


if __name__ == "__main__":
    native = Path(os.environ["DEVECO_SDK_HOME"]) / "default/openharmony/native"
    CACHE.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=CACHE) as folder:
        os.environ["TEMP"] = os.environ["TMP"] = folder
        build(native, Path(folder))

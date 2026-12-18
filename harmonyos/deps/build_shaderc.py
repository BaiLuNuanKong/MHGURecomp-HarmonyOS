"""Cross-build shaderc_combined for OHOS arm64 with the DevEco SDK on Windows."""

import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent
CACHE = HERE.parent / ".cache/shaderc"
OUT = HERE.parent / "build/ohos/arm64-v8a/shaderc-2026.4"
# Match Makefile's bundled releases and archive hashes.
PACKAGES = (
    ("shaderc-2026.4", "google/shaderc", "v2026.4", ".", "LICENSE",
     "f06ce5bcca94e5df7f34e115743597d0ad2e13c5fe9213c67dc8c76031241947"),
    ("glslang-16.6.0", "KhronosGroup/glslang", "16.6.0", "third_party/glslang", "LICENSE.txt",
     "9c09b901149c729df745057dafa815278aaa101b84d2b6e14f16a42de52f97f2"),
    ("SPIRV-Tools-1.4.363.0", "KhronosGroup/SPIRV-Tools", "vulkan-sdk-1.4.363.0",
     "third_party/spirv-tools", "LICENSE",
     "e6c83a215538fbfd265ccf398d3877985055df1273dbed73912bd05307664688"),
    ("SPIRV-Headers-1.4.363.0", "KhronosGroup/SPIRV-Headers", "vulkan-sdk-1.4.363.0",
     "third_party/spirv-headers", "LICENSE",
     "5b3a0d099f5c7649e29c0938476c462e71d66ad89a0bde42fa1ba3eb476956c9"),
)


def unpack(work):
    for name, repo, tag, subdir, _, digest in PACKAGES:
        archive = CACHE / f"{name}.tar.gz"
        source = archive if archive.exists() else work / archive.name
        if source != archive:
            url = f"https://github.com/{repo}/archive/refs/tags/{tag}.tar.gz"
            subprocess.run(["curl.exe", "-fsSL", "--proto", "=https", "--retry", "2",
                            "--connect-timeout", "15", "--max-time", "180",
                            "-o", source, url], check=True)
        if hashlib.sha256(source.read_bytes()).hexdigest() != digest:
            raise SystemExit(f"SHA-256 mismatch: {source}")
        if source != archive:
            source.replace(archive)
        dest = work / "src" / subdir
        dest.mkdir(parents=True, exist_ok=True)
        subprocess.run(["tar.exe", "-xzf", archive, "--strip-components=1", "-C", dest],
                       check=True)


def build(work):
    native = Path(os.environ["DEVECO_SDK_HOME"]) / "default/openharmony/native"
    tools = native / "build-tools/cmake/bin"
    cmake = tools / "cmake.exe"
    unpack(work)
    subprocess.run([
        cmake, "-S", "src", "-B", "b", "-G", "Ninja",
        f"-DCMAKE_MAKE_PROGRAM={tools / 'ninja.exe'}",
        f"-DCMAKE_TOOLCHAIN_FILE={native / 'build/cmake/ohos.toolchain.cmake'}",
        f"-DPython3_EXECUTABLE={sys.executable}",
        "-DOHOS_ARCH=arm64-v8a", "-DOHOS_STL=c++_static", "-DOHOS_SDK_NATIVE_PLATFORM=ohos-26",
        "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_POSITION_INDEPENDENT_CODE=ON",
        # DevEco Clang warns about its toolchain's unused --gcc-toolchain argument.
        "-DSHADERC_ENABLE_WERROR_COMPILE=OFF",
        "-DSHADERC_SKIP_TESTS=ON", "-DSHADERC_SKIP_EXAMPLES=ON",
        "-DSHADERC_SKIP_COPYRIGHT_CHECK=ON", "-DSPIRV_SKIP_EXECUTABLES=ON",
        "-DSPIRV_SKIP_TESTS=ON", "-DSPIRV_WERROR=OFF", "-DSPIRV_TOOLS_BUILD_STATIC=ON",
        "-DENABLE_GLSLANG_BINARIES=OFF", "-DGLSLANG_TESTS=OFF",
    ], cwd=work, check=True)
    jobs = min(12, os.cpu_count() or 1)
    subprocess.run([cmake, "--build", "b", "--target", "shaderc_combined",
                    "--parallel", str(jobs)], cwd=work, check=True)
    install(work)


def install(work):
    stage = work / "package"
    (stage / "lib").mkdir(parents=True)
    (stage / "licenses").mkdir()
    shutil.copyfile(work / "b/libshaderc/libshaderc_combined.a",
                    stage / "lib/libshaderc_combined.a")
    shutil.copytree(work / "src/libshaderc/include/shaderc", stage / "include/shaderc")
    for name, _, _, subdir, license_file, _ in PACKAGES:
        shutil.copyfile(work / "src" / subdir / license_file, stage / "licenses" / f"{name}.txt")
    subprocess.run([sys.executable, "-I", "-B", HERE / "verify_shaderc.py", stage], check=True)
    OUT.parent.mkdir(parents=True, exist_ok=True)
    # Keep the last good archive outside the disposable build tree until commit.
    previous = OUT.with_name(f".{OUT.name}.{work.name}.previous")
    if previous.exists():
        raise FileExistsError(previous)
    try:
        if OUT.exists():
            OUT.rename(previous)
        stage.rename(OUT)
    except (OSError, KeyboardInterrupt):
        if previous.exists() and not OUT.exists():
            previous.rename(OUT)
        raise
    if previous.exists():
        previous.rename(work / "previous")
    print(f"Installed {OUT}")


if __name__ == "__main__":
    CACHE.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=CACHE) as folder:
        os.environ["TEMP"] = os.environ["TMP"] = folder
        os.environ["PYTHONDONTWRITEBYTECODE"] = "1"
        build(Path(folder))

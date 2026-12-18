"""Cross-build FFmpeg's MP4 / H.264 / AAC subset for OHOS arm64 on Windows."""

import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent
CACHE = HERE.parent / ".cache/ffmpeg"
NAME = "ffmpeg-9.0.2"
OUT = HERE.parent / "build/ohos/arm64-v8a" / NAME
SOURCE = f"https://ffmpeg.org/releases/{NAME}.tar.xz"
MAKE = "https://repo.msys2.org/msys/x86_64/make-4.4.1-3-x86_64.pkg.tar.zst"

# FFmpeg has no separate OHOS OS case. Clang selects the OHOS ABI and SDK sysroot.
BUILD = r"""
set -e
export PATH="$PWD/usr/bin:$(/usr/bin/cygpath -u "$DEVECO_SDK_HOME")/default/openharmony/native/llvm/bin:/usr/bin"
export TMPDIR=. LC_ALL=C
command -v make clang
cd ffmpeg-9.0.2
bash ./configure --prefix=../stage --enable-cross-compile --target-os=linux --arch=aarch64 \
  --cc=clang --cxx=clang++ --host-cc=clang --host-cflags=--target=x86_64-pc-windows-msvc --host-ldflags=--target=x86_64-pc-windows-msvc \
  --ar=llvm-ar --nm=llvm-nm --ranlib=llvm-ranlib --strip=llvm-strip \
  --extra-cxxflags=--target=aarch64-linux-ohos --extra-cflags=--target=aarch64-linux-ohos --extra-ldflags=--target=aarch64-linux-ohos \
  --disable-everything --disable-programs --disable-doc --disable-network --disable-autodetect \
  --disable-debug --disable-avdevice --disable-avfilter --disable-swscale --disable-swresample \
  --enable-static --disable-shared --enable-protocol=file --enable-demuxer=mov \
  --enable-parser=h264,aac --enable-decoder=h264,aac --enable-pic --disable-asm > ../configure.log 2>&1 || { tail -30 ../configure.log; exit 1; }
tail -40 ../configure.log
make -j8 install > ../build.log 2>&1 || { tail -40 ../build.log; exit 1; }
tail -8 ../build.log
"""


def fetch(url, digest, work):
    cached = CACHE / url.rsplit("/", 1)[1]
    package = cached if cached.exists() else work / cached.name
    if package != cached:
        subprocess.run(["curl.exe", "-fsSL", "--proto", "=https", "--retry", "2",
                        "--connect-timeout", "15", "--max-time", "240", "-o", package, url],
                       check=True)
    if hashlib.sha256(package.read_bytes()).hexdigest() != digest:
        raise SystemExit(f"SHA-256 mismatch: {package}")
    if package != cached:
        package.replace(cached)
    return cached


def build_env(work):
    # configure logs shell variables. Pass only the toolchain and Windows essentials.
    env = {k: os.environ[k] for k in ("SYSTEMROOT", "COMSPEC", "PATH", "PATHEXT",
                                      "DEVECO_SDK_HOME", "WINDIR")}
    env.update(TEMP=str(work), TMP=str(work), HOME=str(work))
    vswhere = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio/Installer/vswhere.exe"
    vs = subprocess.check_output([vswhere, "-latest", "-products", "*", "-requires",
                                  "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                                  "-property", "installationPath", "-utf8"], encoding="utf-8").strip()
    vcvars = Path(vs) / "VC/Auxiliary/Build/vcvars64.bat"
    if not vs or not vcvars.is_file():
        raise SystemExit("Visual Studio C++ Build Tools required for the host C11 check")
    output = subprocess.check_output(f'cmd.exe /d /c call "{vcvars}" >nul && set',
                                     encoding="mbcs", cwd=work)
    for line in output.splitlines():
        key, _, value = line.partition("=")
        if key.upper() in {"INCLUDE", "LIB", "WINDOWSSDKDIR", "WINDOWSSDKVERSION", "VCTOOLSINSTALLDIR"}:
            env[key] = value
    return env


def build(work):
    env = build_env(work)
    bash = Path(shutil.which("git.exe")).parents[1] / "usr/bin/bash.exe"
    source = fetch(SOURCE, "8c3850283eb25fa026482078a04051e0be17347b09ef81a0849bec15a96e002e", work)
    make = fetch(MAKE, "af0bdba17f06fe037f0194069adaa31a8fe45f1a11381501896aea1fae37bd5d", work)
    subprocess.run(["tar.exe", "-xf", make, "usr/bin/make.exe"], cwd=work, check=True)
    subprocess.run(["tar.exe", "-xf", source], cwd=work, check=True)
    try:
        subprocess.run([bash, "--noprofile", "--norc", "-c", BUILD], cwd=work, env=env, check=True)
    finally:
        for log in ("configure.log", "build.log", f"{NAME}/ffbuild/config.log"):
            if (work / log).exists():
                shutil.copyfile(work / log, CACHE / Path(log).name)

    stage = work / "stage"
    config = (work / NAME / "config_components.h").read_text()
    for feature in ("MOV_DEMUXER", "FILE_PROTOCOL", "H264_DECODER", "AAC_DECODER",
                    "H264_PARSER", "AAC_PARSER"):
        if f"#define CONFIG_{feature} 1" not in config:
            raise SystemExit(f"Missing {feature}")
    install(work, stage, OUT)


def install(work, stage, destination):
    # Verify the exact deliverables together, excluding build-relative pkg-config files.
    package = work / "package"
    (package / "lib").mkdir(parents=True)
    for lib in ("libavformat.a", "libavcodec.a", "libavutil.a"):
        shutil.copyfile(stage / "lib" / lib, package / "lib" / lib)
    shutil.copytree(stage / "include", package / "include")
    shutil.copyfile(work / NAME / "COPYING.LGPLv2.1", package / "COPYING.LGPLv2.1")
    subprocess.run([sys.executable, "-I", "-B", HERE / "verify_ffmpeg.py", package], check=True)
    destination.parent.mkdir(parents=True, exist_ok=True)
    previous = work / "previous"
    if destination.exists():
        destination.rename(previous)
    try:
        package.rename(destination)
    except OSError:
        if previous.exists():
            previous.rename(destination)
        raise
    print(f"Installed {destination}")


if __name__ == "__main__":
    CACHE.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=CACHE) as folder:
        os.environ["TEMP"] = os.environ["TMP"] = folder
        build(Path(folder))

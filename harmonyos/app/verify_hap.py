"""Verify the HarmonyOS MHGURecomp HAP manifest, rawfile assets, ELF headers, and libmain.so symbols."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile


EXPECTED_NEEDED = {
    "libSDL3.so",
    "libace_napi.z.so",
    "libc.so",
    "libhilog_ndk.z.so",
    "libohgame_controller.z.so",
    "libvulkan.so",
    "libz.so",
}

GAMELIB_ALLOWED_NEEDED = {
    "libmain.so",
    "libc.so",
    "libm.so",
    "libdl.so",
}

EXPECTED_RAWFILES = (
    "resources/rawfile/pipelines.list",
    "resources/rawfile/mhgurecomp-cjk.otf",
    "resources/rawfile/licenses/LICENSE",
    "resources/rawfile/licenses/THIRD_PARTY_NOTICES",
)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def resolve_llvm_bin():
    sdk = os.environ.get("DEVECO_SDK_HOME")
    if not sdk and os.environ.get("DEVECO_STUDIO_HOME"):
        sdk = str(Path(os.environ["DEVECO_STUDIO_HOME"]) / "sdk")
    require(bool(sdk), "Set DEVECO_SDK_HOME or DEVECO_STUDIO_HOME to inspect ELF symbols")
    llvm_bin = Path(sdk) / "default/openharmony/native/llvm/bin"
    require((llvm_bin / "llvm-readobj.exe").is_file(), f"Missing llvm-readobj.exe under {llvm_bin}")
    require((llvm_bin / "llvm-nm.exe").is_file(), f"Missing llvm-nm.exe under {llvm_bin}")
    return llvm_bin


def inspect_libmain(lib_bytes, llvm_bin):
    readobj = llvm_bin / "llvm-readobj.exe"
    nm_exe = llvm_bin / "llvm-nm.exe"
    with tempfile.TemporaryDirectory() as tmp:
        so_path = Path(tmp) / "libmain.so"
        so_path.write_bytes(lib_bytes)

        ro = subprocess.run([str(readobj), "--needed-libs", "--sections", str(so_path)],
                            capture_output=True, text=True, check=True)
        needed = []
        in_needed = False
        sections = {}
        cur_name = None
        cur_type = None
        for line in ro.stdout.splitlines():
            s = line.strip()
            if s == "NeededLibraries [":
                in_needed = True
                continue
            if in_needed:
                if s == "]":
                    in_needed = False
                else:
                    needed.append(s)
                continue
            if s.startswith("Name: "):
                cur_name = s.split("Name: ", 1)[1].split(" ")[0]
                cur_type = None
            elif cur_name and s.startswith("Type: "):
                cur_type = s.split("Type: ", 1)[1]
            elif cur_name and s.startswith("Size: "):
                sections[cur_name] = (cur_type or "", int(s.split("Size: ", 1)[1]))

        require(set(needed) == EXPECTED_NEEDED and len(needed) == len(EXPECTED_NEEDED),
                f"unexpected DT_NEEDED: {needed} (expected {sorted(EXPECTED_NEEDED)})")
        for sec in (".init_array", "hle_impls", "services"):
            require(sec in sections and sections[sec][1] > 0, f"missing or empty section {sec}")
        require("SHT_INIT_ARRAY" in sections[".init_array"][0],
                f".init_array unexpected type: {sections['.init_array'][0]}")

        nm_dyn = subprocess.run([str(nm_exe), "-D", "--defined-only", str(so_path)],
                                capture_output=True, text=True, check=True)
        dyn_syms = {line.split()[-1] for line in nm_dyn.stdout.splitlines() if line.strip()}
        require("SDL_main" in dyn_syms, "SDL_main is not dynamically exported in libmain.so")
        require("main" not in dyn_syms, "main must NOT be dynamically exported in libmain.so")

        return {
            "needed": needed,
            "init_array_size": sections[".init_array"][1],
            "hle_impls_size": sections["hle_impls"][1],
            "services_size": sections["services"][1],
            "dyn_export_count": len(dyn_syms),
        }


def verify(path):
    llvm_bin = resolve_llvm_bin()
    with zipfile.ZipFile(path) as hap:
        names = hap.namelist()
        require(names.count("module.json") == 1, "expected one module.json")
        manifest = json.loads(hap.read("module.json"))
        app, module = manifest["app"], manifest["module"]
        require(app["bundleName"] == "io.github.bailunuankong.mhgurecomp", f"wrong bundleName: {app.get('bundleName')}")
        require(module["mainElement"] == "EntryAbility", "wrong mainElement")
        require(any(a["name"] == "EntryAbility" for a in module["abilities"]),
                "missing EntryAbility declaration")
        for section in (app, module):
            require(section.get("requestPermissions", []) == [], "unexpected permissions")

        for name in names:
            if name.startswith("libs/") and not name.endswith("/"):
                require(name.startswith("libs/arm64-v8a/"), f"unexpected ABI in {name}")
        for raw in EXPECTED_RAWFILES:
            require(names.count(raw) == 1, f"missing bundled rawfile: {raw}")

        sizes = {}
        gamelib_info = None
        for lib in ("libSDL3.so", "libmain.so"):
            name = "libs/arm64-v8a/" + lib
            require(names.count(name) == 1, f"expected one {name}")
            data = hap.read(name)
            require(len(data) >= 64 and data[:7] == b"\x7fELF\x02\x01\x01"
                    and data[16:20] == b"\x03\x00\xb7\x00",
                    f"{name} is not an ELF64 little-endian AArch64 shared object")
            sizes[lib] = len(data)
            if lib == "libmain.so":
                info = inspect_libmain(data, llvm_bin)
        gamelib_name = "libs/arm64-v8a/libmhgugame.so"
        if gamelib_name in names:
            require(names.count(gamelib_name) == 1, f"expected one {gamelib_name}")
            gdata = hap.read(gamelib_name)
            require(len(gdata) >= 64 and gdata[:7] == b"\x7fELF\x02\x01\x01"
                    and gdata[16:20] == b"\x03\x00\xb7\x00",
                    f"{gamelib_name} is not an ELF64 little-endian AArch64 shared object")
            with tempfile.TemporaryDirectory() as tmp:
                gpath = Path(tmp) / "libmhgugame.so"
                gpath.write_bytes(gdata)
                gdyn = subprocess.run([llvm_bin / "llvm-readobj.exe", "--dynamic-table", str(gpath)],
                                      capture_output=True, text=True, encoding="utf-8", errors="replace", check=True)
                gneeded = [line.split("[", 1)[1].split("]", 1)[0]
                           for line in gdyn.stdout.splitlines()
                           if "NEEDED" in line and "Shared library:" in line]
                require("libmain.so" in gneeded, f"{gamelib_name} missing libmain.so in DT_NEEDED: {gneeded}")
                require(set(gneeded) <= GAMELIB_ALLOWED_NEEDED, f"{gamelib_name} unexpected DT_NEEDED: {gneeded}")
                gnm = subprocess.run([llvm_bin / "llvm-nm.exe", "-D", "--defined-only", str(gpath)],
                                     capture_output=True, text=True, encoding="utf-8", errors="replace", check=True)
                gexp = {line.split()[-1] for line in gnm.stdout.splitlines() if len(line.split()) >= 3}
                require("mhgugame_tables" in gexp and "mhgugame_cpu_needs" in gexp,
                        f"{gamelib_name} missing mhgugame_tables or mhgugame_cpu_needs export")
                gamelib_info = {"size": len(gdata), "needed": gneeded}
        return sizes, info, gamelib_info


if __name__ == "__main__":
    default_hap = Path(__file__).resolve().parent / "entry/build/default/outputs/default/entry-default-unsigned.hap"
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("hap", nargs="?", default=str(default_hap))
    args = parser.parse_args()
    try:
        sizes, info, gamelib_info = verify(args.hap)
    except (OSError, zipfile.BadZipFile, ValueError, KeyError, TypeError,
            AttributeError, RuntimeError, subprocess.CalledProcessError) as error:
        sys.exit(f"FAIL: {error}")
    hap_size = Path(args.hap).stat().st_size
    print(f"PASS: {args.hap} ({hap_size} bytes)")
    print(f"  libSDL3.so={sizes['libSDL3.so']} B, libmain.so={sizes['libmain.so']} B")
    if gamelib_info:
        print(f"  libmhgugame.so={gamelib_info['size']} B, DT_NEEDED={gamelib_info['needed']}, exports=[mhgugame_tables, mhgugame_cpu_needs]")
    print(f"  SDL_main=exported, main=not-exported, dyn_exports={info['dyn_export_count']}")
    print(f"  sections: .init_array={info['init_array_size']} B, hle_impls={info['hle_impls_size']} B, services={info['services_size']} B")
    print(f"  DT_NEEDED={info['needed']}")
    print(f"  rawfiles={list(EXPECTED_RAWFILES)}")

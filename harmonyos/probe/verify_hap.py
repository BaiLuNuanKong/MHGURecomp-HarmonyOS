"""Check the packaged Vulkan probe manifest and libraries, excluding signatures."""
import argparse
import json
import sys
import zipfile


def require(condition, message):
    if not condition:
        raise ValueError(message)


def verify(path):
    with zipfile.ZipFile(path) as hap:
        names = hap.namelist()
        require(names.count("module.json") == 1, "expected one module.json")
        manifest = json.loads(hap.read("module.json"))
        app, module = manifest["app"], manifest["module"]
        require(app["bundleName"] == "io.github.bailunuankong.mhgurecomp.vkprobe", "wrong bundleName")
        require(module["mainElement"] == "EntryAbility", "wrong mainElement")
        require(any(a["name"] == "EntryAbility" for a in module["abilities"]),
                "missing EntryAbility declaration")
        for section in (app, module):
            require(section.get("requestPermissions", []) == [], "unexpected permissions")

        for name in names:
            if name.startswith("libs/") and not name.endswith("/"):
                require(name.startswith("libs/arm64-v8a/"), f"unexpected ABI in {name}")
        for lib in ("libSDL3.so", "libmain.so"):
            name = "libs/arm64-v8a/" + lib
            require(names.count(name) == 1, f"expected one {name}")
            with hap.open(name) as stream:
                header = stream.read(64)
            require(len(header) == 64 and header[:7] == b"\x7fELF\x02\x01\x01"
                    and header[16:20] == b"\x03\x00\xb7\x00",
                    f"{name} is not an ELF64 little-endian AArch64 shared object")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("hap")
    args = parser.parse_args()
    try:
        verify(args.hap)
    except (OSError, zipfile.BadZipFile, ValueError, KeyError, TypeError,
            AttributeError, RuntimeError) as error:
        sys.exit(f"FAIL: {error}")
    print(f"PASS: {args.hap} (manifest and native library headers only)")

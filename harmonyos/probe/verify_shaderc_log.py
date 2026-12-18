"""Check the last shaderc run in a single probe process's VkProbe log."""
from pathlib import Path
import re
import sys


def verify(log):
    _, start, run = log.rpartition("shaderc_probe begin")
    if not start:
        raise ValueError("no shaderc probe start")
    samples, done, _ = run.partition("shaderc_probe summary passed=6 rejected=1")
    if not done:
        raise ValueError("missing successful shaderc summary")
    found = re.findall(r"shaderc_probe vk=(1\.[12]) stage=(vert|frag|comp) "
                       r"bytes=(\d+) spirv=(1\.\d) module=0\b", samples)
    expected = {(vk, stage) for vk in ("1.1", "1.2") for stage in ("vert", "frag", "comp")}
    if len(found) != 6 or {(vk, stage) for vk, stage, _, _ in found} != expected:
        raise ValueError("missing or duplicate shader stage, target or module")
    for vk, stage, size, version in found:
        if int(size) <= 20 or int(size) % 4 or version > {"1.1": "1.3", "1.2": "1.5"}[vk]:
            raise ValueError(f"invalid SPIR-V for {vk} {stage}")


if __name__ == "__main__":
    try:
        verify(Path(sys.argv[1]).read_text(encoding="utf-8-sig"))
    except (OSError, ValueError, IndexError) as error:
        sys.exit(f"FAIL: {error}")
    print("PASS: six shaderc compilations and Vulkan modules, invalid GLSL rejected")

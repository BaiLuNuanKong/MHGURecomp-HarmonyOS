"""Check triangle submission across resume. Visible output needs a visual check."""
from pathlib import Path
import re
import sys


def verify(log):
    pid = pipeline = first = resumed = None
    background = foreground = False
    verified = False
    for line in log.splitlines():
        prefix, tag, message = line.partition("/VkProbe: ")
        if not tag:
            continue
        current = prefix.split()[2]
        if pid is not None and pid != current:
            raise ValueError("mixed VkProbe processes")
        pid = current
        if match := re.fullmatch(r"triangle pipeline generation=(\d+) size=[1-9]\d*x[1-9]\d*", message):
            pipeline = int(match[1])
        elif message == f"vkQueuePresentKHR result=0 phase=first generation={pipeline} color=blue vertices=3":
            first = pipeline
        elif first and message.startswith("background event="):
            background = True
            foreground = False
            pipeline = resumed = None
        elif background and message == "did foreground":
            foreground = True
        elif foreground and message == f"vkQueuePresentKHR result=0 phase=resume generation={pipeline} color=orange vertices=3":
            resumed = pipeline
        elif resumed and (match := re.fullmatch(r"resume verified generation=(\d+) -> (\d+)", message)):
            if first <= int(match[1]) < resumed == int(match[2]):
                verified = True
    if not verified:
        raise ValueError("missing ordered triangle presents and verified generation increase across resume")


if __name__ == "__main__":
    try:
        verify(Path(sys.argv[1]).read_text(encoding="utf-8-sig"))
    except (OSError, ValueError, IndexError) as error:
        sys.exit(f"FAIL: {error}")
    print("PASS: triangle submitted before and after resume. Check visible triangles manually.")

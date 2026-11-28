#!/usr/bin/env python3
# Puts the SPIR-V arrays of fragments/shaders.hpp in 16 words per line, with
# the shortest hex form. Run it after pasting a new array from glslangValidator:
#   tools/reflow_spirv.py fragments/shaders.hpp
import re
import sys

PER_LINE = 16
path = sys.argv[1]
text = open(path).read()


def reflow(match):
    head, body, tail = match.group(1), match.group(2), match.group(3)
    words = [int(w, 16) for w in re.findall(r"0x[0-9a-fA-F]+", body)]
    lines = ["  " + ", ".join(f"0x{w:x}" for w in words[i:i + PER_LINE]) + "," for i in range(0, len(words), PER_LINE)]
    return head + "\n" + "\n".join(lines) + "\n" + tail


out = re.sub(r"(inline constexpr std::array<std::uint32_t, \d+> \w+_spirv\{)([^}]*)(\};)", reflow, text)
open(path, "w").write(out)

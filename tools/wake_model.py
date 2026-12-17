#!/usr/bin/env python3
"""Turns a microWakeWord model (design/wake/<name>.tflite + its .json manifest) into
firmware/src/boards/touch349/gadget/WakeModel.h:
    python3 tools/wake_model.py hey_jarvis
"""
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
name = sys.argv[1] if len(sys.argv) > 1 else "hey_jarvis"
src = os.path.join(ROOT, "design", "wake", name)
man = json.load(open(src + ".json"))
data = open(src + ".tflite", "rb").read()
m = man["micro"]
dst = os.path.join(ROOT, "firmware", "src", "boards", "touch349", "gadget", "WakeModel.h")
with open(dst, "w") as f:
    f.write(f"#pragma once\n// microWakeWord model \"{man['wake_word']}\" by {man['author']}, made by tools/wake_model.py "
            f"from design/wake/{name}.tflite: do not edit.\n#include <stdint.h>\n\n")
    f.write(f"constexpr const char *WAKE_WORD = \"{man['wake_word']}\";\n")
    f.write(f"constexpr float WAKE_CUTOFF = {m['probability_cutoff']}f;\n")
    f.write(f"constexpr int WAKE_WINDOW = {m['sliding_window_size']};\n")
    f.write(f"constexpr int WAKE_STEP_MS = {m['feature_step_size']};\n")
    f.write(f"constexpr int WAKE_ARENA = {m['tensor_arena_size']};\n")
    f.write(f"alignas(16) static const uint8_t WAKE_MODEL[{len(data)}] = {{\n")
    for i in range(0, len(data), 20):
        f.write("  " + ",".join(str(b) for b in data[i:i + 20]) + ",\n")
    f.write("};\n")
print(f"{dst}: {man['wake_word']}, {len(data)} bytes")

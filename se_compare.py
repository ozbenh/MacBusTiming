#!/usr/bin/env python3
"""se_compare.py <results A> <results B>: the SETiming sections of two results
files side by side, from SETiming v2 or from BusTiming v7 and later, with the ratio B / A of one number of each: the frame column of
the instructions, the accesses with no filler, and medians elsewhere."""
import re
import sys


def parse(path):
    text = open(path, encoding="mac_roman", newline=None).read()
    sect, rows, seen = None, {}, False
    for line in text.split("\n"):
        if line.startswith("SETiming v"):
            seen = True
        if not seen:
            continue
        m = re.match(r"([1-6])\. ", line)
        if m:
            sect = int(m[1])
            continue
        if sect is None:
            continue
        width = {1: 20, 2: 18, 3: 26, 4: 18, 5: 26, 6: 20}[sect]
        name = line[:width].strip()
        nums = re.findall(r"(?<![\w.])\d+(?:\.\d+)?(?![\w.])", line[width:].split(" x")[0])
        if not name or not nums or re.match(r"ID \d|Disk|Volume|fillers|Timer|Raw", name):
            continue
        nums = [float(n) for n in nums]
        if sect == 1 and len(nums) == 3:
            rows[sect, name, "blank clk"] = nums[1]
            rows[sect, name, "frame clk"] = nums[2]
        elif sect == 2 and len(nums) == 8:
            rows[sect, name, "0 fill clk"] = nums[0]
            rows[sect, name, "4 fill clk"] = nums[4]
        elif sect in (3, 5) and len(nums) in (1, 3):
            rows[sect, name, "us"] = nums[len(nums) // 2]
        elif sect == 6 and len(nums) == 5:
            rows[sect, name, "lost ticks"] = nums[2]
        elif sect == 4 and len(nums) >= 9:
            for i, phase in enumerate(("get", "select", "cmd", "wait", "data", "end", "total")):
                rows[sect, name, phase + " us"] = nums[i]
    return rows


a, b = parse(sys.argv[1]), parse(sys.argv[2])
print(f"{'':28}{'':12}{'A':>11}{'B':>11}{'B/A':>8}")
last = None
for key, va in a.items():
    if key not in b:
        continue
    if key[0] != last:
        print(f"-- section {key[0]}")
        last = key[0]
    vb = b[key]
    ratio = f"{vb / va:8.2f}" if va else f"{'-':>8}"
    print(f"{key[1]:28}{key[2]:12}{va:11.2f}{vb:11.2f}{ratio}{'  <--' if va and abs(vb / va - 1) > 0.1 else ''}")

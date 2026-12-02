#!/usr/bin/env python3
import argparse
from pathlib import Path
import sys

def encode(tokens):
    lines = ["[VULKAN-ICD-ARGV-UTF8-HEX-V1]\n"]
    for token in tokens:
        data = token.encode("utf-8", errors="strict")
        lines.append(f"{len(data)}:{data.hex()}\n")
    return "".join(lines).encode("ascii")

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", required=True)
    args, tokens = parser.parse_known_args()
    if tokens and tokens[0] == "--": tokens = tokens[1:]
    Path(args.output).write_bytes(encode(tokens))

if __name__ == "__main__": main()

#!/usr/bin/env python3
"""Replay case connection events through the patched HCI stack without a radio."""

import argparse
import os
from pathlib import Path
import subprocess
import tempfile

import prepare_sdk

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    prepare_sdk.check(args.sdk)
    stack = args.sdk / "lib/btstack"
    source = stack / "src"
    flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-g", "-O1",
             "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
             "-DENABLE_CLASSIC", "-DENABLE_BLE", "-I", ROOT, "-I", source]
    for folder in ("yxml", "micro-ecc", "rijndael", "bluedroid/decoder/include", "bluedroid/encoder/include"):
        flags += ["-I", stack / "3rd-party" / folder]
    if args.sanitize:
        flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-no-pie"]
    modules = ["btstack_util", "btstack_memory", "btstack_memory_pool", "hci_cmd",
               "btstack_linked_list", "hci_dump", "ad_parser"]
    with tempfile.TemporaryDirectory(prefix="case-sdk-") as directory:
        binary = Path(directory) / "case-sdk"
        subprocess.run([args.cc, *flags, ROOT / "tests/case_sdk_test.c", ROOT / "src/btstack/case_find.c",
                        *(source / f"{name}.c" for name in modules), "-o", binary], check=True)
        subprocess.run([binary], check=True)


if __name__ == "__main__":
    main()

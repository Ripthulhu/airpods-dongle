#!/usr/bin/env python3
"""Retain build identity strings in the firmware's flash image."""
import argparse
import hashlib
import re
import subprocess
from pathlib import Path


def stamp(library, output, label="FDK"):
    if re.fullmatch(r"[A-Z][A-Z0-9_]*", label) is None:
        raise ValueError("Fingerprint label must contain uppercase letters, digits or underscores")
    digest = hashlib.sha256(library.read_bytes()).hexdigest()
    symbol = "airpods_codec_fingerprint" if label == "FDK" else f"airpods_{label.lower()}_fingerprint"
    write_stamp(output, symbol, f"APDG_{label}_SHA256:{digest}")


def write_stamp(output, symbol, value):
    text = f'const char {symbol}[] = "{value}";\n'
    if not output.is_file() or output.read_text() != text:
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text(text)


def stamp_source(source, output, game_target):
    git = ["git", "-C", str(source)]
    try:
        checkout = Path(subprocess.check_output([*git, "rev-parse", "--show-toplevel"], text=True,
                                               stderr=subprocess.DEVNULL).strip()).resolve()
        commit = subprocess.check_output([*git, "rev-parse", "HEAD"], text=True, stderr=subprocess.DEVNULL).strip()
        dirty = subprocess.check_output([*git, "status", "--porcelain", "--untracked-files=all"], text=True,
                                        stderr=subprocess.DEVNULL)
    except (OSError, subprocess.CalledProcessError):
        checkout, commit, dirty = None, "", "unverified"
    if checkout != source.resolve() or dirty or not re.fullmatch(r"[0-9a-f]{40}", commit):
        commit = "unverified"
    write_stamp(output, "airpods_source_identity", f"APDG_SOURCE:{commit}:GAME_MS:{game_target}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--library", type=Path)
    mode.add_argument("--source", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--label", default="FDK")
    parser.add_argument("--game-target", choices=("15", "60"))
    args = parser.parse_args()
    if args.source:
        if not args.game_target:
            parser.error("--source requires --game-target")
        stamp_source(args.source, args.output, args.game_target)
    else:
        stamp(args.library, args.output, args.label)

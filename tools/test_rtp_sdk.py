#!/usr/bin/env python3
"""Exercise the pinned RTP writer, endpoint lifecycle and L2CAP handoff."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile

from test_volume_sdk import function
from test import RELEASE_PLAYBACK_FLAGS, RELEASE_RESTART_FLAGS, playback_lifecycle_sources, usb_game_verification_sources

ROOT = Path(__file__).resolve().parents[1]


def write_rtp_sdk_include(sdk, directory):
    base = Path(sdk) / "lib/btstack"
    manifest = json.loads((ROOT / "patches/sdk.json").read_text())
    for group in ("btstack_rtp", "btstack"):
        for name, digest in manifest[group]["patched"].items():
            if hashlib.sha256((base / name).read_bytes()).hexdigest() != digest:
                raise ValueError(f"Unknown SDK source for RTP test: {name}")
    source = base / "src"
    parts = []
    for name, functions in (
        ("btstack_util.c", ("little_endian_store_16", "big_endian_store_16", "big_endian_store_32")),
        ("l2cap.c", ("crc16_calc", "l2cap_setup_header", "l2cap_send_prepared_internal",
                     "uint8_t l2cap_send_prepared", "uint8_t l2cap_send_prepared_owned")),
        ("classic/avdtp_util.c", ("avdtp_reset_stream_endpoint",)),
        ("classic/avdtp_source.c", ("avdtp_source_setup_media_header",
                                    "avdtp_source_stream_send_media_payload_rtp_with_skip",
                                    "avdtp_source_stream_send_media_payload_rtp")),
    ):
        contents = (source / name).read_text()
        if name == "l2cap.c":
            start = contents.index("static const uint16_t crc16_table[")
            parts.append(contents[start:contents.index("\n};", start) + 3])
        if name == "classic/avdtp_source.c":
            parts.append(next(line for line in contents.splitlines()
                              if line.startswith("#define AVDTP_MEDIA_PAYLOAD_HEADER_SIZE ")))
        parts.extend(function(contents, f) for f in functions)
    (Path(directory) / "rtp_sdk.inc").write_text("\n\n".join(parts) + "\n")


def sdk_compile_args(sdk):
    return ["-DENABLE_CLASSIC", "-I", str(ROOT), "-I", str(Path(sdk) / "lib/btstack/src")]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="rtp-sdk-") as directory:
        write_rtp_sdk_include(args.sdk, directory)
        flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-g", "-O1"]
        if args.sanitize:
            flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-no-pie"]
        binary = Path(directory) / "rtp-sdk"
        subprocess.run([args.cc, *flags, *sdk_compile_args(args.sdk), "-I", directory,
                        str(ROOT / "tests/rtp_sdk_test.c"), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
        # Link the dongle's send loop to those same pinned functions and inspect the submitted bytes.
        playback_lifecycle_sources(Path(directory))
        usb_game_verification_sources(Path(directory))
        sdk_object = Path(directory) / "rtp-sdk.o"
        subprocess.run([args.cc, *flags, *sdk_compile_args(args.sdk), "-I", directory,
                        "-Dmain=rtp_sdk_unit_main", "-c", str(ROOT / "tests/rtp_sdk_test.c"),
                        "-o", str(sdk_object)], check=True)
        crossed = Path(directory) / "avdtp-crossed.o"
        subprocess.run([args.cc, *flags, *sdk_compile_args(args.sdk), "-Wno-unused-parameter",
                        "-Wno-unused-variable", "-Wno-unused-but-set-variable",
                        "-c", str(ROOT / "tests/avdtp_crossed_sdk.c"), "-o", str(crossed)], check=True)
        for name, source, configuration in (
            ("pipeline", "playback_pipeline_test.c", []),
            ("idle-restart", "playback_idle_test.c", RELEASE_RESTART_FLAGS),
            ("game-restart", "usb_game_verification_test.c", RELEASE_RESTART_FLAGS),
            ("pause-release", "playback_pause_test.c", RELEASE_PLAYBACK_FLAGS),
            ("pipeline-release", "usb_low_latency_timing_test.c", RELEASE_PLAYBACK_FLAGS),
        ):
            pipeline = Path(directory) / name
            extra = ["-DPLAYBACK_SDK_CROSSED", str(crossed)] if name == "idle-restart" else []
            subprocess.run([args.cc, *flags, *configuration, "-DPLAYBACK_SDK_RTP", "-Wno-unused-function",
                            "-include", str(ROOT / "src/btstack/phone_relay.h"),
                            "-I", directory, "-I", str(ROOT / "tests"), *extra,
                            str(ROOT / "tests" / source), str(sdk_object), "-lm", "-o",
                            str(pipeline)], check=True)
            subprocess.run([str(pipeline)], check=True)
            print(f"PASS pinned-SDK RTP {name}", flush=True)


if __name__ == "__main__":
    main()

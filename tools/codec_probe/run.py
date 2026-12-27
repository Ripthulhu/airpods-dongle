#!/usr/bin/env python3
"""Check the linked firmware's codec heap in ARM emulation, with a runtime reserve."""
import argparse
import hashlib
import json
import pathlib
import re
import shutil
import struct
import subprocess
import sys


RUNTIME_RESERVE_BYTES = 64 * 1024
RAM_START, RAM_END = 0x20000000, 0x20080000
CODEC_RAM_FUNCTIONS = {
    "dct": "_Z6dct_IVPliPi",
    "fft": "_Z3fftiPlPi",
    "fft_rad2": "_Z7dit_fftPliPK8FIXP_SPKi",
    "mdct": "_Z10mdct_blockP6mdct_tPKliPliiPK8FIXP_SPKiPs",
    "ldfiltbank": "_Z28InvMdctTransformLowDelay_fdkPliS_S_i",
    "transform": "_Z28FDKaacEnc_Transform_Real_EldPKlPliiPiiS2_iS1_",
    "band_nrg": "_Z33FDKaacEnc_CalcBandEnergyOptimLongPKlPiPKiiPlS4_",
    "line_pe": "_Z19FDKaacEnc_calcSfbPeP15PE_CHANNEL_DATAPKlS2_iiiPKiS4_",
    "ms_stereo": "_Z28FDKaacEnc_MsStereoProcessingPP8PSY_DATAPP15PSY_OUT_CHANNELPKiPiS7_iiiiS6_",
    "mic_worker": "aacp_mic_dec_worker_step",
    "mic_pcm": "aacp_mic_pcm_read",
    "usb_fifo": "tu_fifo_write_n",
    "usb_timer": "usb_timer_callback",
    "usb_task": "tinyusb_task",
    "usb_tx": "tud_audio_tx_done_pre_load_cb",
    "usb_rx": "tud_audio_rx_done_post_read_cb",
    "usb_mic": "aacp_mic_usb_read",
    "usb_ingress": "audio_slot_push_data",
    "memcpy": "memcpy",
    "memmove": "memmove",
    "memset": "memset",
    "scale": "_Z11scaleValuesPlii",
    "fixpoint_math": "_Z8fDivNormllPi",
    "quantize": "_Z26FDKaacEnc_QuantizeSpectrumiiiPKiPKliS0_PsiPj",
    "bit_cnt": "_Z20FDKaacEnc_codeValuesPsiiP13FDK_BITSTREAM",
    "dyn_bits": "_Z21FDKaacEnc_dynBitCountP13BITCNTR_STATEPKsPKjPKiiiiiS6_P12SECTION_DATAS6_S6_S6_j",
    "aacenc_tns": "_Z19FDKaacEnc_TnsDetectP8TNS_DATAPK10TNS_CONFIGP8TNS_INFOiPKlii",
}
CODEC_RAM_TABLES = {
    "aacEnc_rom": "FDKaacEnc_mTab_3_4",
    "eld_analysis": "ELDAnalysis480",
    "eld_synthesis": "LowDelaySynthesis480",
    "eld_window": "SineWindow480",
    "eld_sine": "SineTable480",
    "eld_rotation_real": "RotVectorReal240",
    "eld_rotation_imag": "RotVectorImag240",
}


def codec_ram_functions(symbols):
    """Check a live function from each selected archive member after linking."""
    result = {}
    for member, name in CODEC_RAM_FUNCTIONS.items():
        matches = re.findall(r"^([0-9a-fA-F]+)\s+[Tt]\s+" + re.escape(name) + r"$",
                             symbols, re.MULTILINE)
        if len(matches) != 1 or not RAM_START <= int(matches[0], 16) < RAM_END:
            raise ValueError(f"Shared codec kernel is not linked into main RAM: {member}")
        result[member] = int(matches[0], 16)
    return result


def codec_ram_tables(symbols):
    """Verify duplex transform and quantizer tables in the SDK's SRAM copy."""
    rows = [[field.strip() for field in line.split("|")] for line in symbols.splitlines()]
    result = {}
    for member, name in CODEC_RAM_TABLES.items():
        matches = [row for row in rows if len(row) == 7 and row[0] == name]
        if len(matches) != 1 or matches[0][3] != "OBJECT" or matches[0][6] != ".data":
            raise ValueError(f"Encoder codec tables are not linked into main RAM: {member}")
        try:
            address, size = int(matches[0][1], 16), int(matches[0][4], 16)
        except ValueError as error:
            raise ValueError(f"Invalid encoder codec table symbol: {member}") from error
        if not size or not RAM_START <= address < address + size <= RAM_END:
            raise ValueError(f"Encoder codec tables are not linked into main RAM: {member}")
        # GNU nm calls all symbols in the mixed executable .data section T.
        # Its System-V output retains the actual ELF OBJECT type and section.
        result[member] = address
    return result


def firmware_heap(header, symbols):
    """Only the pinned RP2350 ARM32 executable layout has this heap contract."""
    if len(header) < 52 or header[:7] != b"\x7fELF\x01\x01\x01":
        raise ValueError("Expected a little-endian ELF32 firmware executable")
    kind, machine, version = struct.unpack_from("<HHI", header, 16)
    if (kind, machine, version) != (2, 40, 1):
        raise ValueError("Expected an ARM firmware executable")
    found = {}
    for line in symbols.splitlines():
        match = re.fullmatch(r"([0-9a-fA-F]+)\s+[A-Za-z]\s+(end|__StackLimit)", line)
        if match:
            name = match[2]
            if name in found:
                raise ValueError(f"Duplicate firmware heap symbol: {name}")
            found[name] = int(match[1], 16)
    if set(found) != {"end", "__StackLimit"}:
        raise ValueError("Firmware must define end and __StackLimit")
    start, limit = found["end"], found["__StackLimit"]
    if not RAM_START <= start < limit <= RAM_END or (start | limit) & 7:
        raise ValueError("Firmware heap is outside the supported aligned RP2350 RAM layout")
    capacity = limit - start
    if capacity <= RUNTIME_RESERVE_BYTES:
        raise ValueError("Firmware heap cannot retain the 64 KiB runtime reserve")
    return capacity


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify_library(firmware, codec_sha256, label="FDK"):
    stamps = set(re.findall(rb"APDG_" + label.encode("ascii") + rb"_SHA256:([0-9a-f]{64})\x00", firmware))
    if stamps != {codec_sha256.encode("ascii")}:
        raise ValueError(f"{label} codec archive does not match the fingerprint linked into this firmware")


def firmware_word(firmware, symbols, name):
    """Read a retained ARM32 word from its exact file-backed load segment."""
    firmware_heap(firmware[:52], symbols)
    addresses = re.findall(r"^([0-9a-fA-F]+)\s+[RrDd]\s+" + re.escape(name) + "$",
                           symbols, re.MULTILINE)
    if len(addresses) != 1 or int(addresses[0], 16) & 3:
        raise ValueError(f"Firmware must retain one aligned {name}")
    address = int(addresses[0], 16)
    offset = struct.unpack_from("<I", firmware, 28)[0]
    entry_size, count = struct.unpack_from("<HH", firmware, 42)
    if entry_size != 32 or not 0 < count <= 128 or offset < 52 or offset + entry_size * count > len(firmware):
        raise ValueError("Unsupported or truncated firmware program headers")
    values = []
    for entry in range(count):
        kind, file_offset, virtual, _, size, memory_size, _, _ = struct.unpack_from(
            "<IIIIIIII", firmware, offset + entry * entry_size)
        if kind != 1:
            continue
        if size > memory_size or file_offset + size > len(firmware) or virtual + size > 1 << 32:
            raise ValueError("Invalid firmware load segment")
        if virtual <= address and address + 4 <= virtual + size:
            values.append(struct.unpack_from("<I", firmware, file_offset + address - virtual)[0])
    if len(values) != 1:
        raise ValueError(f"Invalid or unmapped firmware word: {name}")
    return values[0]


def phone_worker_bytes(firmware, symbols):
    """Read sizeof(worker_t) retained by this firmware, never the current source layout."""
    size = firmware_word(firmware, symbols, "airpods_phone_worker_storage_bytes")
    if not 4096 <= size <= 65536 or size & 3:
        raise ValueError("Invalid phone worker storage size")
    return size


def verify_usb_only(firmware, symbols):
    """A relay-enabled ELF must never skip the LHDC/worker memory check."""
    if b"APDG_LHDC_SHA256:" in firmware:
        raise ValueError("USB-only firmware contains an LHDC fingerprint")
    forbidden = ("airpods_phone_worker_storage_bytes", "airpods_lhdc_fingerprint",
                 "phone_codec_", "phone_benchmark_", "a2dp_sink_init", "avdtp_sink_init",
                 "lhdc48_", "aptx_", "OI_CODEC_SBC_Decode")
    for line in symbols.splitlines():
        fields = line.split()
        if len(fields) != 3:
            continue
        _, kind, name = fields
        # Local inline compatibility stubs may remain in an unoptimized build.
        if name.startswith(forbidden) or (kind == "T" and name.startswith(("phone_sink_", "phone_worker_"))):
            raise ValueError(f"USB-only firmware contains phone relay code: {name}")


def relay_library(args):
    library = args.lhdc_library
    if getattr(args, "usb_only", False) != (library is None):
        raise ValueError("Specify exactly one of --usb-only or --lhdc-library")
    return library.resolve() if library is not None else None


def eld_cbr_bandwidth(firmware, symbols):
    value = firmware_word(firmware, symbols, "airpods_eld_cbr_bandwidth_hz")
    if value not in (0, 16000, 18000, 20000):
        raise ValueError("Unsupported linked ELD CBR bandwidth")
    return value


def invalidate_outputs(firmware):
    # Only this ELF's named flash artifacts; never recurse or follow an output symlink.
    for suffix in (".uf2", ".bin", ".hex", ".uf2.pending"):
        firmware.with_suffix(suffix).unlink(missing_ok=True)


def convert_uf2(picotool, firmware, pending, family, abs_block):
    command = [picotool, "uf2", "convert", "--quiet", str(firmware), str(pending),
               "-t", "uf2", "--family", family]
    if abs_block:
        command.append("--abs-block")
    converted = subprocess.run(command, capture_output=True, text=True, timeout=60)
    if converted.returncode or not pending.is_file() or pending.stat().st_size == 0:
        raise ValueError("UF2 conversion failed:\n" + converted.stdout + converted.stderr)


def input_hashes(firmware, library, lhdc_library):
    directory = pathlib.Path(__file__).resolve().parent
    root = directory.parents[1]
    checks = [directory / name for name in ("run.py", "probe.c", "profile_checks.h", "startup.c", "probe.ld")]
    if lhdc_library is not None:
        checks += [directory / "lhdc_quality.h", root / "3rd-party/lhdcv5/lhdc48_bench_fixture.h",
                   root / "tests/lhdc/music_reference.h"]
    checks += [root / "tools/check_usb_audio.py"]
    checks += [root / "src/btstack/aaceld_quality.h"]
    return {"firmware_sha256": digest(firmware), "codec_sha256": digest(library),
            "lhdc_sha256": digest(lhdc_library) if lhdc_library is not None else None,
            "validation_sha256": hashlib.sha256(b"\0".join(path.read_bytes() for path in checks)).hexdigest()}


def current_output(args, firmware, receipt):
    try:
        saved = json.loads(receipt.read_text())
        if (not isinstance(saved,dict) or saved.get("usb_audio_mode") != getattr(args,"usb_audio",None)
                or saved.get("usb_explicit_feedback") is not getattr(args,"usb_explicit_feedback",False)
                or saved.get("eld_cbr_bandwidth_hz") != getattr(args,"eld_cbr_bandwidth",20000)
                or saved.get("fdk_pcm_bits") != 32):
            return False
        return isinstance(saved, dict) and saved.get("passed") is True and all(saved.get(key) == value for key, value in
            input_hashes(firmware, args.library.resolve(), relay_library(args)).items()) and \
            saved.get("uf2_sha256") == digest(firmware.with_suffix(".uf2"))
    except (ValueError, OSError):
        return False


def run(args):
    directory = pathlib.Path(__file__).resolve().parent
    root = directory.parents[1]
    output = (args.output or root / "build" / "codec-probe").resolve()
    receipt = output / "memory-check.json"
    firmware = args.firmware.resolve()
    if firmware.suffix != ".elf":
        raise ValueError("Expected the linked firmware .elf path")
    # Only the CMake missing-output recovery rule may reuse an unchanged receipt.
    # Explicit rechecks always invalidate and repeat every check.
    if getattr(args, "if_current", False) and current_output(args, firmware, receipt):
        return
    invalidate_outputs(firmware)
    try:
        output.mkdir(parents=True, exist_ok=True)
        # A failed or interrupted recheck cannot leave a stale passing receipt.
        receipt.unlink(missing_ok=True)
        validate(args, directory, root, output, receipt, firmware)
    except BaseException:
        try:
            receipt.unlink(missing_ok=True)
        finally:
            invalidate_outputs(firmware)
        raise


def validate(args, directory, root, output, receipt, firmware):
    library, lhdc_library = args.library.resolve(), relay_library(args)
    if not firmware.is_file() or not library.is_file():
        raise ValueError("The built firmware ELF and FDK archive are required")
    if lhdc_library is not None and not lhdc_library.is_file():
        raise ValueError("The relay firmware's LHDC archive is required")
    compiler = shutil.which(args.compiler)
    nm = shutil.which(args.nm)
    emulator = shutil.which("qemu-system-arm")
    picotool = shutil.which(args.picotool)
    if compiler is None or nm is None or emulator is None or picotool is None:
        raise ValueError("The ARM compiler, matching nm, qemu-system-arm and picotool are required")
    before = input_hashes(firmware, library, lhdc_library)
    usb_formats=None
    usb_mode=getattr(args,"usb_audio",None)
    explicit_feedback=getattr(args,"usb_explicit_feedback",False)
    if explicit_feedback and not usb_mode:
        raise ValueError("Explicit feedback validation requires a USB audio format")
    if usb_mode:
        checked=subprocess.run([sys.executable,str(root/"tools/check_usb_audio.py"),str(firmware),
                                *(["--s16-only"] if usb_mode=="s16" else []),
                                *(["--explicit-feedback"] if explicit_feedback else [])],
                               capture_output=True,text=True,timeout=10)
        if checked.returncode:
            raise ValueError("USB descriptor validation failed:\n" + checked.stderr)
        usb_formats=json.loads(checked.stdout)
    firmware_data = firmware.read_bytes()
    verify_library(firmware_data, before["codec_sha256"])
    if lhdc_library is not None:
        verify_library(firmware_data, before["lhdc_sha256"], "LHDC")
    symbols = subprocess.run([nm, "--defined-only", str(firmware)], capture_output=True,
                             text=True, timeout=10, check=True).stdout
    if lhdc_library is None:
        verify_usb_only(firmware_data, symbols)
        worker_bytes = 0
    else:
        worker_bytes = phone_worker_bytes(firmware_data, symbols)
    capacity = firmware_heap(firmware_data[:52], symbols)
    codec_ram = codec_ram_functions(symbols)
    table_symbols = subprocess.run([nm, "--defined-only", "--format=sysv", str(firmware)],
                                   capture_output=True, text=True, timeout=10, check=True).stdout
    codec_tables = codec_ram_tables(table_symbols)
    bandwidth = eld_cbr_bandwidth(firmware_data, symbols)
    if bandwidth != getattr(args, "eld_cbr_bandwidth", 20000):
        raise ValueError("Requested ELD CBR bandwidth does not match linked firmware")
    budget = capacity - RUNTIME_RESERVE_BYTES
    fdk = root / "3rd-party" / "fdk-aac"
    command = [compiler, "-mcpu=cortex-m33", "-mthumb", "-march=armv8-m.main+fp+dsp",
               "-mfloat-abi=softfp", "-mcmse", "-O2", "-g", "-ffreestanding",
               "-Wall", "-Wextra", "-Werror", "-DFDK_AIRPODS_PROFILE=1",
               "-DFDK_DONGLE_PCM32=1", f"-DAACELD_CBR_BANDWIDTH={bandwidth}",
               f"-DPROBE_HEAP_BYTES={budget}", "-I", str(root / "src/btstack")]
    for module in ("libAACenc", "libAACdec", "libSYS"):
        command += ["-isystem", str(fdk / module / "include")]
    command += ["-nostartfiles", f"-Wl,-T,{directory / 'probe.ld'}",
                str(directory / "startup.c"), str(directory / "probe.c"), str(library)]
    required_modes = ["usb_mic"]
    if lhdc_library is not None:
        command += [f"-DPROBE_PHONE_WORKER_BYTES={worker_bytes}",
                    "-I", str(root / "3rd-party" / "lhdcv5"), str(lhdc_library)]
        required_modes.append("phone_lhdc")
    command += ["-Wl,--start-group", "-lc", "-lm", "-lnosys", "-Wl,--end-group"]
    modes, builds, transcripts = {}, [], []
    for mode in required_modes:
        elf = output / f"codec-probe-{mode}.elf"
        compiled = subprocess.run(command + [f"-DPROBE_PHONE_MODE={int(mode == 'phone_lhdc')}",
                                             "-o", str(elf)],
                                  capture_output=True, text=True, timeout=60)
        builds.append(f"MODE {mode}\n" + compiled.stdout + compiled.stderr)
        (output / "build.log").write_text("".join(builds))
        if compiled.returncode:
            raise ValueError("Codec probe compilation failed:\n" + builds[-1])
        result = subprocess.run([emulator, "-M", "mps2-an500", "-nographic",
                                 "-semihosting-config", "enable=on,target=native",
                                 "-kernel", str(elf)],
                                capture_output=True, text=True, timeout=60)
        transcript = result.stdout + result.stderr
        transcripts.append(f"MODE {mode}\n" + transcript)
        (output / "result.log").write_text("".join(transcripts))
        if result.returncode:
            raise ValueError("Codec memory check failed:\n" + transcript)
        if mode == "usb_mic":
            complete = "SUCCESS frames=16 checksum=4105af5d" in transcript
        else:
            complete = re.search(rf"^PHONE_LHDC frames=64 encodes=32 worker_bytes={worker_bytes} checksum=[0-9a-f]{{8}}$",
                                 transcript, re.MULTILINE) is not None
            quality = re.findall(r"^PHONE_QUALITY cycle=([01]) reference_samples=819 "
                                 r"gain_ppm=(\d+)/(\d+) snr_above_30db=1$", transcript, re.MULTILINE)
            complete = complete and [entry[0] for entry in quality] == ["0", "1"] and all(
                995000 <= int(gain) <= 1005000 for entry in quality for gain in entry[1:])
        if (not complete or "CHECKS complete" not in transcript
                or transcript.count("PCM_ABI encoder_bits=32 decoder_bits=32\n") != 1
                or (mode == "usb_mic" and (
                    transcript.count("HISTORICAL_FIXTURE mono_bandwidth=auto stereo_bandwidth=0\n") != 1
                    or transcript.count("PCM_DECODER complete_q31_output=1 lower16_preserved=1\n") != 1
                    or transcript.count("MATRIX_HISTORICAL bandwidth=0 frames=960 configurations=10 fixed_hashes=1\n") != 1
                    or transcript.count(f"CANDIDATE_CBR bandwidth={bandwidth} rates=5 frames=480 retained_mic=1\n") != 1
                    or transcript.count("LEGACY_LC_MIC rates=192000,256000 frame=1024 input_bits=16 frames=192 max_au=1024\n") != 1
                    or transcript.count("PROFILE_INPUT preinit_info=1 control_state_guard=1 invalid_init=1 valid_retry=1\n") != 1))):
            raise ValueError("Codec probe did not complete every required check")
        peaks = re.findall(r"^HEAP_PEAK bytes=(\d+)$", transcript, re.MULTILINE)
        if len(peaks) != 1 or not 0 < int(peaks[0]) <= budget:
            raise ValueError("Codec probe returned an invalid heap high-water mark")
        modes[mode] = {"peak_codec_heap_break_bytes": int(peaks[0]),
                       "remaining_after_peak_bytes": capacity - int(peaks[0])}
        if mode == "phone_lhdc":
            modes[mode]["quality"] = [{"reference_pairs": 819, "gain_ppm": [int(entry[1]), int(entry[2])],
                                        "snr_above_30db": True} for entry in quality]
    peak = max(mode["peak_codec_heap_break_bytes"] for mode in modes.values())
    if before != input_hashes(firmware, library, lhdc_library):
        raise ValueError("Firmware or codec archive changed during validation")
    # Convert to a non-flashable sibling first. A failed/interrupted conversion cannot
    # expose a partial UF2 under the documented flash filename.
    pending = firmware.with_suffix(".uf2.pending")
    convert_uf2(picotool, firmware, pending, args.uf2_family, args.uf2_abs_block)
    if before != input_hashes(firmware, library, lhdc_library):
        raise ValueError("Firmware or codec archive changed during UF2 conversion")
    summary = {**before, "uf2_sha256": digest(pending), "heap_capacity_bytes": capacity,
               "codec_ram_function_addresses": codec_ram,
               "codec_ram_table_addresses": codec_tables,
               "usb_audio_mode":usb_mode,"usb_audio_formats":usb_formats,
               "usb_explicit_feedback":explicit_feedback,
               "fdk_pcm_bits":32,"eld_cbr_bandwidth_hz":bandwidth,
               "probe_only_heap_diagnostic_bss_bytes":12,
               "runtime_reserve_bytes": RUNTIME_RESERVE_BYTES, "probe_budget_bytes": budget,
               "phone_worker_storage_bytes": worker_bytes, "modes": modes,
               "peak_codec_heap_break_bytes": peak,
               "remaining_after_peak_bytes": capacity - peak,
               "passed": True, "hardware_tested": False}
    receipt.write_text(json.dumps(summary, indent=2) + "\n")
    pending.replace(firmware.with_suffix(".uf2"))
    print("".join(transcripts), end="")
    print(f"Codec memory check passed: {capacity - peak} bytes remain at the emulated peak; "
          f"{RUNTIME_RESERVE_BYTES} bytes were reserved for other runtime use.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--firmware", required=True, type=pathlib.Path,
                        help="exact linked airpods_dongle.elf")
    parser.add_argument("--library", required=True, type=pathlib.Path,
                        help="codec archive linked into that firmware")
    inputs = parser.add_mutually_exclusive_group(required=True)
    inputs.add_argument("--usb-only", action="store_true", help="verify that Bluetooth phone input is absent")
    inputs.add_argument("--lhdc-library", type=pathlib.Path,
                        help="exact LHDC archive linked into the Bluetooth phone relay firmware")
    parser.add_argument("--compiler", default="arm-none-eabi-gcc")
    parser.add_argument("--nm", default="arm-none-eabi-nm")
    parser.add_argument("--picotool", default="picotool", help="matching Pico SDK picotool executable")
    parser.add_argument("--uf2-family", default="rp2350-arm-s")
    parser.add_argument("--uf2-abs-block", action="store_true", help="Pico SDK RP2350 A2 compatibility flag")
    parser.add_argument("--if-current", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--usb-audio", choices=("s16","float"), help="check linked USB descriptors before publication")
    parser.add_argument("--usb-explicit-feedback", action="store_true", help="require an explicit playback feedback endpoint")
    parser.add_argument("--eld-cbr-bandwidth", type=int, choices=(0,16000,18000,20000), default=20000,
                        help="must match the bandwidth word retained in the linked firmware")
    parser.add_argument("--output", type=pathlib.Path)
    args = parser.parse_args()
    try:
        run(args)
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        print(f"Codec validation failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

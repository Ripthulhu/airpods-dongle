#!/usr/bin/env python3
"""Run host regression tests against the production protocol and buffer code."""

import argparse
import os
import pathlib
import re
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
RELEASE_PLAYBACK_FLAGS = [
    "-DAIRPODS_GAME_MODE_LOW_LATENCY_TRIAL=1",
    "-DAIRPODS_PIXEL_PACKET_PACING=1",
    "-DAIRPODS_USB_EXPLICIT_FEEDBACK=1",
]
RELEASE_RESTART_FLAGS = [*RELEASE_PLAYBACK_FLAGS, "-DAIRPODS_USB_ELD_RTP_RESTART=1"]


def uac_sources(directory):
    source = (ROOT / "src/tinyusb/uac.c").read_text()
    start = source.index(" void usb_mic_take_losses(")
    callback = source.index(" bool tud_audio_tx_done_pre_load_cb(", start)
    end = source.index("\n }", callback) + 3
    counters = re.search(r"(?m)^ static _Atomic uint32_t mic_zero_samples,[^;]+;", source).group()
    (directory / "uac_mic_callback.inc").write_text(counters + "\n" + source[start:end])
    start = source.index(" const uint32_t sample_rates[]")
    end = source.index(" void usb_audio_set_route(")
    declarations = source[start:end]
    start = source.index(" static union {")
    end = source.index(" //void led_blinking_task", start)
    declarations += source[start:end]
    functions = []
    for name in ["usb_audio_set_route", "usb_audio_available", "usb_audio_mode_task", "usb_speaker_stop", "usb_mic_update_request", "usb_mic_take_request",
                 "tinyusb_service_interval_us",
                 "usb_mic_requested", "usb_mic_take_losses", "usb_host_active", "usb_volume_set_revision", "usb_volume_set_generation", "tinyusb_task", "tinyusb_control_task",
                 "tud_mount_cb", "tud_umount_cb", "tud_suspend_cb", "usb_volume_refresh_confirmed", "tud_resume_cb",
                 "tud_audio_mic_clock_get_request", "tud_audio_clock_get_request",
                 "tud_audio_clock_set_request", "tud_audio_feature_unit_get_request",
                 "tud_audio_feature_unit_set_request", "tud_audio_get_req_entity_cb",
                 "tud_audio_set_req_entity_cb", "tud_audio_fb_done_cb", "tud_audio_set_itf_close_EP_cb",
                 "tud_audio_set_itf_cb", "tud_audio_rx_done_post_read_cb",
                 "tud_audio_tx_done_pre_load_cb", "audio_task", "audio_control_task"]:
        match = re.search(r"(?m)^\s*(?:static )?(?:void|bool|uint32_t) " + name + r"\([^;]*?\)\s*\{", source)
        if match is None:
            raise ValueError(f"Missing UAC function: {name}")
        start = match.start()
        end = source.index("{", start) + 1
        depth = 1
        while depth:
            depth += (source[end] == "{") - (source[end] == "}")
            end += 1
        body = source[start:end]
        if name == "tud_audio_fb_done_cb":
            body = "#if AIRPODS_USB_EXPLICIT_FEEDBACK\n" + body + "\n#endif"
        functions.append(body)
    (directory / "uac.inc").write_text(declarations + "\n".join(functions))


def usb_descriptor_sources(directory):
    source = (ROOT / "src/tinyusb/usb_descriptors.c").read_text()
    start = source.index("static bool descriptor_audio")
    parts = [source[start:source.index(";", start)+1]]
    for signature in ["void usb_descriptors_set_audio(", "uint8_t const * tud_descriptor_device_cb(",
                      "uint8_t const * tud_descriptor_configuration_cb("]:
        start = source.index(signature)
        end = source.index("\n}", start)+2
        parts.append(source[start:end])
    (directory / "usb_descriptor_selector.inc").write_text("\n".join(parts))


def playback_lifecycle_sources(directory):
    source = (ROOT / "src/btstack/btstack_avdtp_source.c").read_text()
    start=source.index("// Driverless accessory behavior")
    end=source.index("static void audio_slot_push_data(",start)
    (directory / "playback_accessory.inc").write_text(source[start:end])
    start = source.index("static struct {\n    uint32_t aac_calls")
    end = source.index("\nstatic void playback_work_cancel_wait", start)
    (directory / "playback_work_metrics.inc").write_text(source[start:end])
    start = source.index("static void playback_work_cancel_wait(")
    end = source.index("\n}", start) + 2
    (directory / "playback_work_cancel.inc").write_text(source[start:end])
    start = source.index("enum { ENCODE_IDLE")
    end = source.index("\nstatic void playback_encoder_close(void);", start)
    (directory / "playback_encoder_state.inc").write_text(source[start:end])
    start = source.index("static bool aaceld_encoder_init(void) {")
    encoder_reset = source[start:source.index("\n}", start)]
    if re.search(r"\b(rtp_timestamp|aaceld_frame_sequence)\b", encoder_reset):
        raise ValueError("Encoder reset must preserve the media channel timeline")
    start = source.index("{", start) + 1
    end = source.index("\n    if (handleAAC != NULL)", start)
    (directory / "playback_encoder_reset_guard.inc").write_text(
        "static bool production_encoder_reset_guard(void) {" + source[start:end] +
        "\n    return false;\n}\n")
    encoder = []
    lifecycle = []
    for signature in ["bool dongle_playback_encode_run(", "void dongle_playback_encode_complete(",
                      "static void playback_encoder_close(",
                      "static bool playback_encoder_defer_configuration("]:
        match = re.search(r"(?m)^" + re.escape(signature) + r"[^;]*?\{", source)
        if match is None:
            raise ValueError("Missing production encoder job function: " + signature)
        start = match.start()
        end = source.index("\n}", start) + 2
        (lifecycle if "close(" in signature or "defer_configuration(" in signature else encoder).append(source[start:end])
    (directory / "playback_encoder_job.inc").write_text("\n".join(encoder))
    (directory / "playback_encoder_lifecycle.inc").write_text("\n".join(lifecycle))
    start=source.index("bool dongle_playback_probe_armed(void) {")
    end=source.index("\nuint16_t dongle_playback_trace(", start)
    (directory / "playback_late_packet.inc").write_text(source[start:end])
    start = source.index("uint16_t dongle_playback_usb_queue(")
    end = source.index("\n}", start) + 2
    (directory / "playback_usb_queue.inc").write_text(source[start:end])
    bitrate_functions = []
    for signature in ["static int playback_eld_rate_update(", "static bool playback_eld_steady_route(",
                      "static bool playback_bitrate_eligible(", "void dongle_playback_airpods_credits(",
                      "static void playback_bitrate_game_packet(", "static void playback_bitrate_transport_stalled(",
                      "static void playback_bitrate_suspend(", "static bool playback_bitrate_restart_current(",
                      "static bool playback_bitrate_apply(", "static void playback_bitrate_poll(",
                      "static void a2dp_demo_timer_stop(a2dp_media_sending_context_t * context)",
                      "uint16_t dongle_playback_adaptive_snapshot("]:
        match = re.search(r"(?m)^" + re.escape(signature) + r"[^;]*?\{", source)
        if match is None:
            raise ValueError("Missing adaptive playback function: " + signature)
        start = match.start()
        end = source.index("\n}", start) + 2
        bitrate_functions.append(source[start:end])
    (directory / "playback_bitrate.inc").write_text("\n".join(bitrate_functions))
    # Pipeline tests simulate the encoder and radio but use the real bitrate policy.
    (directory / "playback_pressure.inc").write_text("\n".join(
        fn for fn in bitrate_functions if fn.startswith((
            "static bool playback_bitrate_eligible(", "static void playback_bitrate_game_packet(",
            "static void playback_bitrate_transport_stalled(", "static bool playback_bitrate_restart_current(",
            "static void playback_bitrate_poll("))))
    defaults = []
    for declaration in ["static playback_game_t playback_game", "static bool a2dp_accept_incoming",
                        "static uint8_t game_buffer_ms", "static bool game_buffer_ready",
                        "static bool reconnect_policy_supported",
                        "static bool playback_released", "static uint8_t release_peer",
                        "static bool playback_release_pending", "static uint32_t release_revision",
                        "static uint16_t release_cid"]:
        start = source.index(declaration)
        defaults.append(source[start:source.index(";", start) + 1])
    (directory / "playback_defaults.inc").write_text("\n".join(defaults))
    clock_functions = []
    for signature in ["static void playback_clock_store(", "static void playback_clock_accrue(",
                      "static void playback_clock_debit(", "static void playback_clock_switch(",
                      "static void playback_adjust_cancel_stream("]:
        match = re.search(r"(?m)^" + re.escape(signature) + r"[^;]*?\{", source)
        if match is None:
            raise ValueError("Missing playback clock function: " + signature)
        start = match.start()
        end = source.index("\n}", start) + 2
        clock_functions.append(source[start:end])
    (directory / "playback_cancel.inc").write_text("\n".join(clock_functions))
    functions = []
    for signature in ["static int playback_encoder_failed(",
                      "bool get_a2dp_connected_flag()", "bool avdtp_disconnect_and_scan(void)",
                      "bool bridge_phone_open(void)",
                      "static void signaling_connect_failed(", "static void connect_selected_media(", "void avdtp_source_establish_stream(void)",
                      "void dongle_playback_connect_requested(void)",
                      "static void playback_release_close(void)",
                      "uint16_t dongle_routing_snapshot(", "uint8_t dongle_routing_request(",
                      "static void playback_preferences_load(", "static bool playback_preference_busy(",
                      "uint8_t dongle_playback_game_buffer(", "uint8_t dongle_reconnect_policy(",
                      "uint8_t dongle_playback_configure(",
                      "void dongle_playback_mic_request_changed(",
                      "bool dongle_playback_mic_ready(", "bool dongle_playback_mic_recover(",
                      "uint32_t dongle_playback_mic_recovery_revision(",
                      "void dongle_playback_mic_recovery_abort(",
                      "uint8_t dongle_playback_game_mode(", "uint8_t dongle_playback_game_toggle(",
                      "void dongle_playback_receive_buffer_sent(",
                      "static void playback_reconnect_poll(", "void dongle_playback_poll(void)"]:
        start = source.index("\n" + signature) + 1
        end = source.index("\n}", start) + 2
        functions.append(source[start:end])
    (directory / "playback_lifecycle.inc").write_text("\n".join(functions))
    # packet_handler's per-event handlers, still sliced because they share the media session state.
    for name, signature in [("playback_delay_report", "static void delay_report_received("),
                            ("playback_release", "static void signaling_connection_released("),
                            ("playback_media_established", "static void media_connection_established("),
                            ("playback_reject", "static void signaling_command_rejected("),
                            ("playback_media_released", "static void media_connection_released(")]:
        start = source.index("\n" + signature) + 1
        end = source.index("\n}", start) + 2
        (directory / (name + ".inc")).write_text(source[start:end])

    functions = []
    for signature in ["static void playback_encoder_stamp(", "static bool playback_encoder_scope_current(",
                      "static void playback_encoder_discard(",
                      "static bool playback_encoder_packet_current(",
                      "static void playback_clock_store(", "static void playback_clock_debit(",
                      "static void playback_clock_accrue(", "static void playback_clock_switch(",
                      "static void playback_adjust_cancel_stream(",
                      "static void a2dp_demo_timer_stop(a2dp_media_sending_context_t * context)",
                      "static void playback_transport_recover(",
                      "static int fill_sbc_audio_buffer(",
                      "static bool playback_aac_packet_submit(", "static int fill_aac_audio_buffer(",
                      "static void playback_prepare_packet(a2dp_media_sending_context_t *context, uint32_t now)",
                      "static void avdtp_audio_timeout_handler(",
                      "static void a2dp_demo_send_media_packet("]:
        if "\n" + signature not in source:
            continue
        match=re.search(r"(?m)^"+re.escape(signature)+r"[^;]*?\{",source)
        if match is None:raise ValueError("Missing playback function: "+signature)
        start = match.start()
        end = source.index("\n}", start) + 2
        functions.append(source[start:end])
    start = source.index("// One bounded attempt on the current normal USB stream.")
    repair = source[start:source.index("static void playback_audio_work(", start)]
    production_pcm = []
    for signature in ["static uint32_t audio_slot_capacity(void) {", "static void playback_pcm_push_measured(",
                      "static bool playback_usb_burst_scope(void) {", "static bool playback_usb_duplex_headroom(void) {",
                      "static bool playback_usb_duplex_retained(",
                      "static bool playback_usb_normal_scope(void) {",
                      "static bool playback_usb_grant_has_receiver_margin(void) {",
                      "static bool playback_usb_normal_headroom(void) {",
                      "static bool playback_usb_finish_pending_grant(",
                      "static bool playback_usb_late_prepare(",
                      "static uint32_t playback_usb_normal_catchup_limit(",
                      "static void audio_slot_push_data(",
                      "void audio_slot_push_samples(", "void audio_slot_push_float(",
                      "static uint16_t audio_pcm_read(", "static void playback_audio_work(",
                      "bool dongle_playback_take_usb_send_wake(", "bool dongle_playback_usb_grant_due(",
                      "bool dongle_playback_usb_duplex_due(",
                      "bool dongle_playback_prepare_duplex_pair(",
                      "void dongle_playback_encode_due("]:
        start = source.index("\n" + signature) + 1
        end = source.index("\n}", start) + 2
        if signature=="static void playback_audio_work(":
            production_pcm.append(repair)
        production_pcm.append(source[start:end])
    (directory / "playback_pipeline.inc").write_text("\n".join(production_pcm))
    pause = []
    for signature in ("void set_usb_streaming(", "uint8_t dongle_playback_game_mode(",
                      "static void playback_encoder_mic_changed(", "void dongle_playback_mic_request_changed("):
        start = source.index("\n" + signature) + 1
        end = source.index("\n}", start) + 2
        pause.append(source[start:end])
    (directory / "playback_pause_usb.inc").write_text("\n".join(pause))
    start = source.index("\nstatic void bridge_input_pcm_push(") + 1
    end = source.index("\n}", start) + 2
    shared = source[start:end]
    start = source.index("\nvoid bridge_phone_pcm_push(") + 1
    end = source.index("\n}", start) + 2
    (directory / "playback_phone_push.inc").write_text(shared + "\n" + source[start:end])
    recovery = []
    for signature in ["static bool phone_output_recovery_owned(", "bool bridge_phone_recovering(void)",
                      "static bool playback_phone_recovery_poll("]:
        start = source.index("\n" + signature) + 1
        end = source.index("\n}", start) + 2
        recovery.append(source[start:end])
    (directory / "playback_phone_recovery.inc").write_text("\n".join(recovery))
    instrumentation = '''
#include "playback_test_hooks.h"
'''
    rtp_functions = []
    for signature in ["static void playback_accessory_signal(", "static bool playback_eld_steady_route("]:
        fn = re.search(r"(?m)^"+re.escape(signature)+r"[^;]*?\{", source)
        if fn is None:
            raise ValueError("Missing USB route fixture function: " + signature)
        rtp_functions.append(source[fn.start():source.index("\n}", fn.start()) + 2])
    (directory / "playback_eld_rtp.inc").write_text("\n".join(rtp_functions))
    (directory / "playback_timing.inc").write_text(instrumentation+"\n".join(functions))

    functions = []
    start = source.index("enum { RESTART_IDLE,")
    (directory / "playback_transport_state.inc").write_text(source[source.index("// Scope the local Start response"):start])
    end = source.index("static bool playback_restart_poll(", start)
    (directory / "playback_restart_state.inc").write_text(source[start:end])
    start = source.index("static uint8_t playback_restart_source(void) {")
    end = source.index("static void signaling_command_accepted(", start)
    closed = source.index("static void playback_restart_channel_changed(void) {")
    (directory / "playback_restart.inc").write_text(source[closed:source.index("\n}", closed)+2] + "\n" + source[start:end])
    for signature in ["bool get_a2dp_connected_flag()", "static void playback_idle_reset(void) {",
                      "static bool playback_scan_recovering_usb(void) {", "bool dongle_playback_defer_scan(void) {",
                      "static bool playback_pcm_warm(void) {",
                      "static void a2dp_demo_timer_stop(a2dp_media_sending_context_t * context){",
                      "static int playback_encoder_failed(",
                      "static void call_clock_init(",
                      "static bool a2dp_demo_timer_start(a2dp_media_sending_context_t * context){",
                      "static bool playback_claim_transport_current(", "static bool playback_claim_current(",
                      "static uint8_t playback_request_start(", "static bool playback_claim_begin(", "static bool playback_park_unowned_open(", "static void playback_claim_suspend(",
                      "static void playback_accessory_signal(", "static uint32_t playback_usb_program(",
                      "static bool playback_shared_pause_source(", "static bool playback_shared_pause_current(",
                      "static void playback_note_shared_pause(", "bool dongle_playback_shared_pause_recent(",
                      "void dongle_playback_shared_pause(", "static bool playback_shared_pause_refused(",
                      "bool dongle_playback_auto_standby(", "uint32_t dongle_playback_return_signal(", "static bool passive_start_ready(",
                      "static void playback_idle_poll(",
                      "void dongle_playback_ownership_changed(bool owned)",
                      "bool bridge_phone_open(void)", "void bridge_phone_start_requested(void)", "bool bridge_phone_ready(void)",
                      "static bool phone_output_recovery_owned(", "bool bridge_phone_recovering(void)",
                      "static void suspend_recovery_handler(",
                      "static void playback_transport_recover(", "static bool playback_phone_recovery_poll(",
                      "void set_usb_streaming(bool flag)", "void bridge_phone_stop(void)",
                      "void bridge_phone_drop_pcm(", "bool bridge_call_open(", "bool bridge_call_ready(",
                      "void bridge_call_stop("]:
        start = source.index("\n" + signature) + 1
        end = source.index("\n}", start) + 2
        functions.append(source[start:end])
    (directory / "playback_idle.inc").write_text("\n".join(functions))
    start = source.index("        case AVDTP_SI_ACCEPT_START:")
    end = source.index("        default:", start)
    (directory / "playback_accept.inc").write_text(source[start:end])
    for name in ("playback_timing", "playback_bitrate", "playback_idle", "playback_lifecycle"):
        path = directory / (name + ".inc")
        prefix = '' if name == "playback_timing" else '#include "playback_work_metrics.inc"\n'
        if name != "playback_lifecycle":
            prefix += '#include "playback_work_cancel.inc"\n'
        path.write_text(prefix + path.read_text())


def usb_game_verification_sources(directory):
    source = (ROOT / "src/btstack/btstack_avdtp_source.c").read_text()
    functions=[]
    for signature in ["static void playback_media_sent(void)", "static bool playback_usb_verify_scope(",
                      "void dongle_playback_handoff_returned(",
                      "uint8_t dongle_playback_game_mode(",
                      "uint8_t dongle_output_codec(", "static uint8_t playback_input(",
                      "uint16_t dongle_playback_status(",
                      "static void playback_usb_verify_cancel(", "static void playback_usb_verify_started(",
                      "static bool playback_usb_verify_poll(", "static void playback_usb_verify_sent("]:
        match=re.search(r"(?m)^"+re.escape(signature)+r"[^;]*?\{",source)
        if match is None:
            raise ValueError("Missing USB verification function: "+signature)
        start=match.start()
        end=source.index("\n}",start)+2
        functions.append(source[start:end])
    start=source.index("    // USB/Game Mode receive-buffer policy")
    end=source.index("    playback_idle_poll(now);",start)+len("    playback_idle_poll(now);")
    # Keep the actual pre-worker invalidation, not a test-only policy substitute.
    begin=source.index("void dongle_playback_poll(void)")
    gate=source.index("    (void)playback_usb_verify_poll(now);",begin)
    gate_end=source.index("\n",gate)
    functions.append("static void production_game_poll(void) {\n"
                     "    uint32_t now=btstack_run_loop_get_time_ms();\n"+
                     source[gate:gate_end]+"\n"+source[start:end]+"\n}\n")
    (directory/"usb_game_verification.inc").write_text("\n".join(functions))


def main_button_sources(directory):
    source = (ROOT / "src/main.c").read_text(encoding="utf-8")
    start=source.index("bool usb_timer_callback(")
    end=source.index("\n}",start)+2
    (directory/"main_usb_timer.inc").write_text(source[start:end])
    start=source.index("bool dongle_audio_busy(void)")
    end=source.index("\n}",start)+2
    busy=source[start:end]
    start=source.index("        bool fully_idle =")
    end=source.index(";",start)+1
    if source.rfind("async_context_acquire_lock_blocking(ctx);",0,start) < source.rfind("async_context_release_lock(ctx);",0,start):
        raise ValueError("Idle policy must be sampled while the Bluetooth lock is held")
    (directory/"main_idle_policy.inc").write_text(busy+"\nstatic bool main_fully_idle(mic_decoder_lifecycle_t decoder) {\n"+
        source[start:end]+"\n    return fully_idle;\n}\n")
    playback = (ROOT / "src/btstack/btstack_avdtp_source.c").read_text()
    start = playback.index("uint16_t dongle_playback_diagnostics(")
    (directory / "playback_performance.inc").write_text(playback[start:playback.index("\n}", start) + 2])
    start=source.index("// Keep Bluetooth actions in thread context")
    end=source.index("// ---------- parameters",start)
    (directory/"main_button_actions.inc").write_text(source[start:end])
    start=source.index("// Manual volume history")
    end=source.index("// Runtime BOOTSEL",start)
    (directory/"main_volume_trace.inc").write_text(source[start:end])
    start=source.index("        if (aacp_mic_update_owner(usb_mic_take_request(&mic_wanted))) {")
    end=source.index("\n        }",start)+10
    (directory / "main_mic_request.inc").write_text(
        "static void main_mic_request(mic_decoder_lifecycle_t *state) {\n"
        "    mic_decoder_lifecycle_t decoder=*state; bool mic_wanted;\n"+
        source[start:end]+"\n    *state=decoder;\n}\n")
    start=source.index("        // The idle microphone decoder")
    end=source.index("        ble_scan_set_runtime_pauses(",start)
    (directory / "main_phone_handover.inc").write_text(
        "static void main_phone_handover(mic_decoder_lifecycle_t *state) {\n"
        "    mic_decoder_lifecycle_t decoder=*state;\n"+
        source[start:end]+"\n    *state=decoder;\n}\n")
    start=source.index("// Runtime BOOTSEL is deliberately separate")
    end=source.index("\nstatic const char pairing_storage_status",start)
    (directory/"main_bootsel.inc").write_text(source[start:end])
    start=end
    end=source.index("\nint main()",start)
    (directory/"main_pairing_storage.inc").write_text(source[start:end])
    loop = source.index("    mic_decoder_lifecycle_t decoder = {0};")
    start = source.index("        uint32_t now_ms =", loop)
    end = source.index("        bt_hci_phone_poll();", start)
    (directory / "main_button_poll.inc").write_text(
        "static void main_button_poll(uint32_t *last_sample) {\n"
        "    uint32_t button_sample_ms=*last_sample;\n" + source[start:end] +
        "    (void)mic_wanted; (void)bluetooth_started;\n"
        "    *last_sample=button_sample_ms;\n"
        "    async_context_release_lock(ctx);\n}\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    parser.add_argument("--sanitize", action="store_true")
    args = parser.parse_args()
    subprocess.run([sys.executable, str(ROOT / "tools/gen_protocol.py"), "--check"], cwd=ROOT, check=True)
    tests = {
        "peer": ["tests/peer_test.c"],
        "button_gesture": ["tests/button_gesture_test.c"],
        "led": ["-Itests/led_stubs", "tests/led_test.c"],
        "radio_clock": ["tests/radio_clock_test.c"],
        "radio_study": ["-Itests/radio_study_stubs", "-Itests/hci_stubs", "-DAIRPODS_TEST_USB_A2DP_PRIORITY=1",
                        "tests/radio_study_test.c"],
        "study_lhdc_reciprocal": ["-DLHDC_DIRECT_RECIPROCAL=1", "-I3rd-party/lhdcv5/port",
                                  "-ffunction-sections", "-Wl,--gc-sections",
                                  "tests/lhdc_recip_test.c", "-lm"],
        "realtime_metrics": ["tests/realtime_metrics_test.c"],
        "runtime_watch": ["tests/runtime_watch_test.c"],
        "main_button_lock": ["tests/main_button_lock_test.c"],
        "playback_inspect": ["tests/playback_inspect_test.c"],
        "playback_duck": ["tests/playback_duck_test.c", "-lm"],
        "accessory_automation": ["tests/accessory_automation_test.c"],
        "playback_accessory": ["tests/playback_accessory_test.c", "-lm"],
        "playback_accessory_radio0076": ["-DAIRPODS_EXPERIMENTAL_RADIO0076=1", "tests/playback_accessory_test.c", "-lm"],
        "slot": ["-Itests/slot_stubs", "tests/slot_test.c"],
        "hci": ["-Itests/hci_stubs", "tests/hci_test.c"],
        "hci_radio_study": ["-Itests/hci_stubs", "-Itests/radio_study_stubs", "-DAIRPODS_RADIO_STUDY=1",
                            "-DAIRPODS_TEST_USB_A2DP_PRIORITY=0", "-ffunction-sections", "-Wl,--gc-sections",
                            "tests/hci_test.c", "src/btstack/radio_study.c"],
        "phone_sink": ["-Itests/phone_sink_stubs", "tests/phone_sink_test.c"],
        "phone_call": ["-DAIRPODS_ENABLE_BLUETOOTH_CALLS=1", "-Itests/phone_call_stubs", "tests/phone_call_test.c"],
        "phone_call_disabled": ["-Itests/phone_call_stubs", "tests/phone_call_test.c"],
        "phone_call_audio": ["tests/phone_call_audio_test.c", "-lm"],
        "phone_worker": ["tests/phone_worker_test.c", "-pthread"],
        "phone_benchmark": ["tests/phone_benchmark_test.c"],
        "phone_control_protocol": ["tests/phone_control_protocol_test.c"],
        "phone_control": ["-Itests/phone_control_stubs", "tests/phone_control_test.c"],
        "ble_scan": ["-Itests/ble_scan_stubs", "tests/ble_scan_test.c"],
        "dongle_finder": ["-Itests/finder_stubs", "tests/dongle_finder_test.c"],
        "dongle_case_battery": ["-Itests/case_stubs", "tests/dongle_case_battery_test.c"],
        "playback": ["tests/playback_test.c", "-lm"],
        "playback_options": ["tests/playback_options_test.c"],
        "playback_options_low_latency": ["-DAIRPODS_GAME_MODE_LOW_LATENCY_TRIAL=1", "tests/playback_options_test.c"],
        "playback_bitrate": ["tests/playback_bitrate_test.c"],
        "playback_pressure": [*RELEASE_PLAYBACK_FLAGS, "-Wno-unused-function", "tests/playback_pressure_test.c", "-lm"],
        "playback_adjust": ["tests/playback_adjust_test.c", "-lm"],
        "playback_delay": ["-DHOST_TEST_VISIBILITY", "-Itests/codec_stubs", "tests/playback_delay_test.c",
                           "src/btstack/a2dp_codec_configuration.c", "tests/codec_stubs/codec_link_defaults.c"],
        "playback_lifecycle": ["tests/playback_lifecycle_test.c"],
        "playback_buttons": ["-DHOST_TEST_VISIBILITY", "-Itests/avrcp_stubs", "tests/playback_buttons_test.c",
                             "src/btstack/avrcp_connection.c", "tests/avrcp_stubs/avrcp_link_defaults.c"],
        "playback_timing": ["tests/playback_timing_test.c"],
        "playback_encoder_job": ["-Wno-unused-function", "tests/playback_encoder_job_test.c"],
        "phone_continuity": ["-Wno-unused-function", "tests/phone_continuity_test.c"],
        "phone_catchup": ["-Wno-unused-function", "tests/phone_catchup_test.c", "-lm"],
        "playback_trace": ["tests/playback_trace_test.c"],
        "playback_float": ["tests/playback_float_test.c", "-lm"],
        "playback_q31": ["tests/playback_q31_test.c", "-lm"],
        "fdk_input_buffer": ["tests/fdk_input_buffer_test.c"],
        "fdk_input_buffer_q31": ["-DFDK_DONGLE_PCM32=1", "tests/fdk_input_buffer_test.c"],
        "playback_pipeline": ["-Wno-unused-function", "tests/playback_pipeline_test.c", "-lm"],
        "playback_pause": ["-Wno-unused-function", "tests/playback_pause_test.c", "-lm"],
        "pixel_packet_pacing": ["-DAIRPODS_PIXEL_PACKET_PACING=1", "-Wno-unused-function",
                                "tests/pixel_packet_pacing_test.c", "-lm"],
        "pixel_packet_pacing_feedback": ["-DAIRPODS_PIXEL_PACKET_PACING=1", "-DAIRPODS_USB_EXPLICIT_FEEDBACK=1",
                                         "-Wno-unused-function", "tests/pixel_packet_pacing_test.c", "-lm"],
        "playback_idle": ["tests/playback_idle_test.c", "-lm"],
        "usb_game_verification": ["tests/usb_game_verification_test.c", "-lm"],
        "aacp": ["-Itests/aacp_stubs", "tests/aacp_test.c"],
        "airpods_update": ["-Itests/aacp_stubs", "tests/airpods_update_test.c"],
        "aacp_routing": ["tests/aacp_routing_test.c"],
        "dongle_settings": ["tests/dongle_settings_test.c"],
        "att": ["-Itests/aacp_stubs", "-Wno-unused-function", "tests/att_test.c"],
        "usb_control": ["tests/usb_control_test.c"],
        "uac": ["tests/uac_test.c"],
        "uac_feedback": ["-DAIRPODS_USB_EXPLICIT_FEEDBACK=1", "tests/uac_test.c"],
        "usb_feedback_clock": ["-DAIRPODS_USB_EXPLICIT_FEEDBACK=1", "-DAIRPODS_PIXEL_PACKET_PACING=1",
                               "-Wno-unused-function", "tests/usb_feedback_clock_test.c", "-lm"],
        "uac_s16": ["-DAIRPODS_USB_FLOAT=0", "tests/uac_test.c"],
        "uac_s16_feedback": ["-DAIRPODS_USB_FLOAT=0", "-DAIRPODS_USB_EXPLICIT_FEEDBACK=1", "tests/uac_test.c"],
        "usb_descriptor_selector": ["tests/usb_descriptor_selector_test.c"],
        "volume_sync": ["tests/volume_sync_test.c"],
        "volume_authority": ["tests/volume_authority_test.c"],
        "playback_volume": ["-DHOST_TEST_VISIBILITY", "-Itests/volume_stubs", "-Itests/media_stubs",
                            "tests/playback_volume_test.c", "src/btstack/bluetooth_volume.c", "src/tinyusb/media_control.c"],
        "usb_volume": ["-DHOST_TEST_VISIBILITY", "-DLINKED_USB_VOLUME", "-DAIRPODS_USB_EXPLICIT_FEEDBACK=1",
                       "-Itests/volume_stubs", "-Itests/media_stubs", "tests/usb_volume_test.c", "tests/uac_test.c",
                       "src/btstack/bluetooth_volume.c", "src/tinyusb/media_control.c"],
        "avrcp_reconnect": ["-DHOST_TEST_VISIBILITY", "-Itests/avrcp_stubs", "tests/avrcp_reconnect_test.c",
                            "src/btstack/avrcp_connection.c", "tests/avrcp_stubs/avrcp_link_defaults.c"],
        "volume_trace": ["tests/volume_trace_test.c"],
        "volume_trace_console": ["tests/volume_trace_console_test.c"],
        "main_button_actions": ["tests/main_button_actions_test.c"],
        "main_usb_timer": ["tests/main_usb_timer_test.c"],
        "main_idle": ["tests/main_idle_test.c"],
        "bootsel_request": ["tests/bootsel_request_test.c"],
        "dongle_protocol": ["tests/dongle_protocol_test.c"],
        "protocol_vectors": ["tests/protocol_vectors_test.c"],
        "dongle_control": ["-Itests/aacp_stubs", "-Itests/cdc_stubs", "-Wno-unused-function", "tests/dongle_control_test.c"],
        "dongle_rpc": ["-Itests/aacp_stubs", "-Itests/cdc_stubs", "-Wno-unused-function", "tests/dongle_rpc_test.c"],
        "dongle_lease": ["-Itests/aacp_stubs", "-Itests/cdc_stubs", "-Wno-unused-function", "tests/dongle_lease_test.c"],
        "dongle_setting_lifecycle": ["-Itests/aacp_stubs", "-Itests/cdc_stubs", "-Wno-unused-function", "tests/dongle_setting_lifecycle_test.c"],
        "dongle_features": ["-Itests/aacp_stubs", "-Wno-unused-function", "tests/dongle_features_test.c"],
        "dongle_features_study": ["-Itests/aacp_stubs", "-Wno-unused-function",
                                  "-DAIRPODS_RADIO_STUDY=1", "tests/dongle_features_test.c"],
        "dongle_features_standard_version": ["-Itests/aacp_stubs", "-Wno-unused-function",
                        "-DAIRPODS_DONGLE_VERSION_MAJOR=1", "-DAIRPODS_DONGLE_VERSION_MINOR=2",
                        "-DAIRPODS_DONGLE_VERSION_PATCH=259", "tests/dongle_features_test.c"],
        "dongle_features_radio_version": ["-Itests/aacp_stubs", "-Wno-unused-function",
                        "-DAIRPODS_DONGLE_VERSION_MAJOR=1", "-DAIRPODS_DONGLE_VERSION_MINOR=2",
                        "-DAIRPODS_DONGLE_VERSION_PATCH=259", "-DAIRPODS_EXPERIMENTAL_RADIO0076=1",
                        "tests/dongle_features_test.c"],
        "mic_decoder": ["-Itests/mic_stubs", "-Wno-deprecated-declarations",
                        "tests/mic_decoder_test.c", "-lm"],
        "mic_decoder_q31": ["-DFDK_DONGLE_PCM32=1", "-Itests/mic_stubs", "-Wno-deprecated-declarations",
                            "tests/mic_decoder_test.c", "-lm"],
        "mic_queue_timing": ["-DFDK_DONGLE_PCM32=1", "-DDONGLE_MIC_QUEUE_TIMING=1", "-Itests/mic_stubs",
                             "-Wno-deprecated-declarations", "tests/mic_decoder_test.c", "-lm"],
        "mic_lifecycle": ["tests/mic_lifecycle_test.c"],
        "mic_worker_thread": ["-Itests/mic_stubs", "-Wno-deprecated-declarations",
                              "tests/mic_worker_thread_test.c", "-lm", "-pthread"],
        "mic_worker_thread_q31": ["-DFDK_DONGLE_PCM32=1", "-Itests/mic_stubs", "-Wno-deprecated-declarations",
                                  "tests/mic_worker_thread_test.c", "-lm", "-pthread"],
        "media_control": ["-DAIRPODS_HEAD_TRACKING=1", "-Itests/media_stubs", "tests/media_control_test.c",
                          "src/tinyusb/media_control.c"],
        "head_motion": ["-Itests/media_stubs", "-Itests/cdc_stubs", "tests/head_motion_test.c",
                        "src/btstack/head_motion.c", "src/tinyusb/motion_usb.c"],
        "debug_cdc": ["-Itests/cdc_stubs", "tests/debug_cdc_test.c"],
        "debug_cdc_head_tracking": ["-DAIRPODS_HEAD_TRACKING=1", "-Itests/cdc_stubs", "tests/debug_cdc_test.c"],
    }
    tests["head_motion_game_low_latency"] = ["-DAIRPODS_GAME_MODE_LOW_LATENCY_TRIAL=1", *tests["head_motion"]]
    usb_priority = ["-DAIRPODS_EXPERIMENTAL_RADIO0076=1", "-DAIRPODS_TEST_USB_A2DP_PRIORITY=1"]
    tests["playback_accessory_usb_priority"] = [*usb_priority, *tests["playback_accessory"]]
    tests["hci_usb_priority"] = [*usb_priority, *tests["hci"]]
    tests["dongle_features_motion"] = ["-DAIRPODS_HEAD_TRACKING=1", *tests["dongle_features"]]
    tests["dongle_control_no_relay"] = ["-DAIRPODS_LEGACY_PHONE_RELAY=0", *tests["dongle_control"]]
    tests["dongle_features_no_relay"] = ["-DAIRPODS_LEGACY_PHONE_RELAY=0", *tests["dongle_features"]]
    tests["usb_game_verification_low_latency"] = ["-DAIRPODS_GAME_MODE_LOW_LATENCY_TRIAL=1", *tests["usb_game_verification"]]
    tests["usb_game_verification_fresh_rtp"] = [*RELEASE_RESTART_FLAGS, *tests["usb_game_verification"]]
    tests["playback_idle_game_low_latency"] = ["-DAIRPODS_GAME_MODE_LOW_LATENCY_TRIAL=1", *tests["playback_idle"]]
    tests["playback_idle_fresh_rtp"] = [*RELEASE_RESTART_FLAGS, *tests["playback_idle"]]
    tests["playback_lifecycle_game_low_latency"] = [*RELEASE_PLAYBACK_FLAGS, *tests["playback_lifecycle"]]
    tests["aacp_game_low_latency"] = ["-DAIRPODS_GAME_MODE_LOW_LATENCY_TRIAL=1", *tests["aacp"]]
    tests["aacp_motion"] = [*tests["aacp_game_low_latency"], "-DAIRPODS_HEAD_TRACKING=1",
                             "-Itests/media_stubs", "src/btstack/head_motion.c"]
    tests["playback_pause_game_low_latency"] = [*RELEASE_PLAYBACK_FLAGS, *tests["playback_pause"]]
    tests["usb_low_latency_timing"] = [*RELEASE_PLAYBACK_FLAGS, "-Wno-unused-function",
                                       "tests/usb_low_latency_timing_test.c", "-lm"]
    with tempfile.TemporaryDirectory(prefix="airpods-tests-") as tmp:
        playback_lifecycle_sources(pathlib.Path(tmp))
        usb_game_verification_sources(pathlib.Path(tmp))
        uac_sources(pathlib.Path(tmp))
        usb_descriptor_sources(pathlib.Path(tmp))
        main_button_sources(pathlib.Path(tmp))
        subprocess.run([sys.executable, str(ROOT / "tools/gen_protocol.py"), "--vectors-c",
                        str(pathlib.Path(tmp) / "protocol_vectors.inc")], cwd=ROOT, check=True)
        for name, sources in tests.items():
            binary = pathlib.Path(tmp) / name
            # Extracted playback and button functions omit the original include block.
            command = [args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-g", "-O1",
                       "-include", "src/btstack/phone_relay.h"]
            if args.sanitize:
                command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-no-pie"]
            subprocess.run([*command, "-I", tmp, "-Itests", *sources, "-o", str(binary)], cwd=ROOT, check=True)
            subprocess.run([str(binary)], cwd=ROOT, check=True)
            print(f"PASS {name}", flush=True)
    subprocess.run([sys.executable, "-m", "unittest", "discover", "-s", "tests", "-p", "test_*.py"],
                   cwd=ROOT, check=True)


if __name__ == "__main__":
    main()

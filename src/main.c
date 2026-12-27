#include "pico/cyw43_arch.h"
#include "pico/async_context_threadsafe_background.h"
#include "pico/cyw43_driver.h"
#include "pico/btstack_hci_transport_cyw43.h"
#include "pico/stdlib.h"
#include "btstack_run_loop.h"

#include "btstack/btstack_avdtp_source.h"
#include "btstack/btstack_hci.h"
#include "btstack/btstack_ble_scan.h"
#include "btstack/btstack_aacp.h"
#include "tinyusb/media_control.h"
#if AIRPODS_HEAD_TRACKING
#include "btstack/head_motion.h"
#include "tinyusb/motion_usb.h"
#endif
#include "btstack/aacp_mic_dec.h"
#include "btstack/mic_decoder_lifecycle.h"
#include "btstack/phone_sink.h"
#include "btstack/phone_call.h"
#if AIRPODS_LEGACY_PHONE_RELAY
#include "btstack/phone_worker.h"
#include "btstack/phone_benchmark.h"
#include "btstack/phone_control.h"
#endif
#include "btstack/dongle_finder.h"
#include "tinyusb/dongle_features.h"

#include <stdio.h>
#include <stdatomic.h>
#include "pico/stdlib.h"


#include "btstack_event.h"

#include "hardware/flash.h"
#include "hardware/irq.h"
#include "hardware/gpio.h"
#include "hardware/sync.h"
#include "hardware/structs/ioqspi.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/xip.h"
#include "hardware/clocks.h"
#include "hardware/vreg.h"
#include "hardware/timer.h"
#include "hardware/structs/ioqspi.h"
#include "hardware/structs/sio.h"
#include "hardware/watchdog.h"

#include "tinyusb/uac.h"
#include "tinyusb/debug_cdc.h"
#include "tinyusb/dongle_control.h"
#include "tinyusb/dongle_rpc.h"
#include "tinyusb/airpods_update.h"
#include "pico_w_led.h"
#include "slot_storage.h"
#include "button_gesture.h"
#include "pico/flash.h"
#include "pico/multicore.h"
#include "pico/bootrom.h"
#include "radio_clock.h"
#include "realtime_metrics.h"
#include "runtime_watch.h"
#if AIRPODS_EXPERIMENTAL_RADIO0076
#include "radio0076/radio0076.h"
#endif

// Preserve fault status for the watchdog reboot; do not attempt to resume a fault.
void __attribute__((noreturn)) isr_hardfault(void) {
    runtime_watch_fault(watchdog_hw->scratch,
        *(volatile uint32_t *)0xe000ed28u,*(volatile uint32_t *)0xe000ed2cu);
    if(get_core_num())hw_set_bits(&watchdog_hw->scratch[0],RUNTIME_WATCH_CORE1);
    for (;;) __asm volatile("wfe");
}

// Scratch-X holds encoder PCM; give the decoder worker its own main-RAM stack.
static uint32_t codec_stack[4096] __attribute__((aligned(8)));
static atomic_uint codec_core_state;
static realtime_metric_t usb_service_metric, bluetooth_main_metric, bluetooth_lock_metric;
static uint32_t encode_step_count, encode_step_us, encode_usb_us, encode_bt_us;
static uint32_t bt_irq_us;
static irq_handler_t bluetooth_irq_handler;

static void measure_bluetooth_irq(void) {
    uint32_t flags = save_and_disable_interrupts();
    uint32_t started = time_us_32(), usb_before = usb_service_metric.total_us;
    restore_interrupts(flags);
    bluetooth_irq_handler();
    flags = save_and_disable_interrupts();
    bt_irq_us += time_us_32() - started - (usb_service_metric.total_us - usb_before);
    restore_interrupts(flags);
}

static void install_bluetooth_irq_measurement(async_context_threadsafe_background_t *context) {
    uint32_t flags = save_and_disable_interrupts();
    unsigned irq = context->low_priority_irq_num;
    bluetooth_irq_handler = irq_get_exclusive_handler(irq);
    if (bluetooth_irq_handler) {
        irq_remove_handler(irq, bluetooth_irq_handler);
        irq_set_exclusive_handler(irq, measure_bluetooth_irq);
    }
    restore_interrupts(flags);
}

static void run_prepared_encoder(void) {
    uint32_t irq = save_and_disable_interrupts();
    uint32_t encode_started = time_us_32(), usb_before = usb_service_metric.total_us;
    uint32_t bt_before = bt_irq_us;
    restore_interrupts(irq);
    if (!dongle_playback_encode_run()) return;
    irq = save_and_disable_interrupts();
    uint32_t step = time_us_32() - encode_started;
    uint32_t usb = usb_service_metric.total_us - usb_before;
    uint32_t bt = bt_irq_us - bt_before;
    restore_interrupts(irq);
    ++encode_step_count;
    encode_step_us += step;
    encode_usb_us += usb;
    encode_bt_us += bt;
}

static void realtime_work_print(diagnostic_write_t write, unsigned row) {
    if (row == 0) {
        uint32_t irq = save_and_disable_interrupts();
        realtime_metric_t usb = usb_service_metric, bluetooth = bluetooth_main_metric;
        realtime_metric_t lock = bluetooth_lock_metric;
        restore_interrupts(irq);
        write("[WORK] ms=%lu usb_us=%lu bt_work_us=%lu lock_wait_us=%lu lock_wait_max_us=%lu loops=%lu\n",
               (unsigned long)to_ms_since_boot(get_absolute_time()),
               (unsigned long)usb.total_us, (unsigned long)bluetooth.total_us,
               (unsigned long)lock.total_us, (unsigned long)lock.max_us,
               (unsigned long)bluetooth.count);
    } else if (row == 1) {
        write("[ENCODE_WORK] jobs=%lu step_us=%lu usb_irq_us=%lu bt_irq_us=%lu\n",
               (unsigned long)encode_step_count, (unsigned long)encode_step_us,
               (unsigned long)encode_usb_us, (unsigned long)encode_bt_us);
    }
#if AIRPODS_HEAD_TRACKING
    else if (row == 2) {
        realtime_metric_t motion = head_motion_receive_work();
        head_motion_status_t status = head_motion_status();
        usb_motion_counts_t usb = usb_motion_counts();
        write("[MOTION_WORK] rx_calls=%lu rx_us=%lu rx_max_us=%lu envelopes=%lu poses=%lu queued=%lu submitted=%lu completed=%lu gen=%lu service=%u primary=%u stage=%u rate_hz=%u\n",
               (unsigned long)motion.count, (unsigned long)motion.total_us, (unsigned long)motion.max_us,
               (unsigned long)status.envelopes, (unsigned long)status.poses, (unsigned long)usb.queued,
               (unsigned long)usb.submitted, (unsigned long)usb.completed, (unsigned long)status.generation,
               (unsigned)status.service, (unsigned)status.primary, (unsigned)status.stage, (unsigned)status.rate_hz);
    }
    else if (row == 9) {
        head_motion_parse_stats_t s = head_motion_parse_stats();
        write("[MOTION_PARSE] control=%lu wire=%lu log_reject=%lu inactive=%lu foreign=%lu layout=%lu invalid_time=%lu stale=%lu control_field=%u reject=%u gen=%lu body=%u field=%u log=%u service=%u flags=%u report=%u bytes=%u\n",
              (unsigned long)s.count[MOTION_CONTROL], (unsigned long)s.count[MOTION_WIRE],
              (unsigned long)s.count[MOTION_LOG], (unsigned long)s.count[MOTION_INACTIVE],
              (unsigned long)s.count[MOTION_SERVICE], (unsigned long)s.count[MOTION_LAYOUT],
              (unsigned long)s.count[MOTION_TIME], (unsigned long)s.count[MOTION_STALE],
              (unsigned)s.control_field, (unsigned)s.reason, (unsigned long)s.generation,
              (unsigned)s.shape.body_bytes, (unsigned)s.shape.field, (unsigned)s.shape.log,
              (unsigned)s.shape.service, (unsigned)s.shape.flags, (unsigned)s.shape.report,
              (unsigned)s.shape.record_bytes);
    }
    else if (row == 10) {
        head_motion_clock_stats_t s = head_motion_clock_stats();
        write("[MOTION_CLOCK] zero=%lu high=%lu zero_vectors=%lu pairs=%lu counter_forward=%lu inner_forward=%lu both_forward=%lu gen=%lu primary=%u service=%u kind=%u vectors=%u counter=%u counter_valid=%u inner_valid=%u\n",
              (unsigned long)s.zero_time, (unsigned long)s.high_time, (unsigned long)s.zero_vectors,
              (unsigned long)s.pairs, (unsigned long)s.counter_forward, (unsigned long)s.inner_forward,
              (unsigned long)s.both_forward, (unsigned long)s.generation, (unsigned)s.primary,
              (unsigned)s.service, (unsigned)s.time_kind, (unsigned)s.vectors, (unsigned)s.counter,
              (unsigned)s.counter_valid, (unsigned)s.inner_valid);
    }
#endif
    else if (row >= 3) dongle_playback_work_report(write, row - 3);
}

static void realtime_metrics_print(diagnostic_write_t write, unsigned row) {
    if (row == 0) {
        uint32_t irq = save_and_disable_interrupts();
        realtime_metric_t usb = usb_service_metric, bluetooth = bluetooth_main_metric;
        restore_interrupts(irq);
        uint32_t system_hz = clock_get_hz(clk_sys);
        uint32_t divider256 = radio_clock_divider256(system_hz);
        unsigned long phone_decode_max = 0;
#if AIRPODS_LEGACY_PHONE_RELAY
        phone_decode_max = phone_worker_max_decode_us();
#endif
        write("[TIMING] cpu_hz=%lu spi_hz=%lu usb_calls=%lu usb_max_us=%lu usb_gap_max_us=%lu usb_over500=%lu bt_calls=%lu bt_max_us=%lu bt_gap_max_us=%lu phone_decode_max_us=%lu\n",
               (unsigned long)system_hz, (unsigned long)((uint64_t)system_hz * 128u / divider256),
               (unsigned long)usb.count, (unsigned long)usb.max_us, (unsigned long)usb.max_gap_us,
               (unsigned long)usb.overruns, (unsigned long)bluetooth.count,
               (unsigned long)bluetooth.max_us, (unsigned long)bluetooth.max_gap_us,
               phone_decode_max);
    } else if (row == 1) {
        write("[ENCODER] cancelled=%lu\n", (unsigned long)dongle_playback_encode_cancelled());
    } else if (row == 2) {
        uint32_t irq = save_and_disable_interrupts();
        uint32_t hits = xip_ctrl_hw->ctr_hit, accesses = xip_ctrl_hw->ctr_acc;
        xip_ctrl_hw->ctr_hit = 0;
        xip_ctrl_hw->ctr_acc = 0;
        restore_interrupts(irq);
        write("[XIP] hits=%lu accesses=%lu (read then cleared; counters saturate)\n",
               (unsigned long)hits, (unsigned long)accesses);
    } else if (row == 5) {
        hci_transport_cyw43_stats_t bus;
        hci_transport_cyw43_get_stats(&bus);
        write("[BUS] accepted=%lu committed=%lu blocked=%lu cancelled=%lu fatal=%lu pending=%u pending_ms=%lu max_pending_ms=%lu\n",
            (unsigned long)bus.accepted, (unsigned long)bus.committed,
            (unsigned long)bus.blocked, (unsigned long)bus.cancelled,
            (unsigned long)bus.fatal_errors, (unsigned)bus.pending,
            (unsigned long)bus.pending_ms, (unsigned long)bus.max_pending_ms);
    } else {
        bt_hci_credit_diagnostics_t credits;
        bool known = bt_hci_credit_diagnostics(&credits);
        if (row == 3) {
            write("[CREDITS] known=%u raw_acl=%lu acl_len=%lu limit=%lu free=%lu outstanding=%lu reserved=%lu airpods_events=%lu airpods_packets=%lu airpods_gap_ms=%lu phone_events=%lu phone_packets=%lu phone_gap_ms=%lu\n",
                known ? 1u : 0u, (unsigned long)credits.raw_acl_count, (unsigned long)credits.raw_acl_length,
                (unsigned long)credits.effective_acl_limit, (unsigned long)credits.free_acl_slots,
                (unsigned long)credits.outstanding_acl_packets, (unsigned long)credits.packet_buffer_reserved,
                (unsigned long)credits.airpods.events, (unsigned long)credits.airpods.packets,
                (unsigned long)credits.airpods.max_active_gap_ms, (unsigned long)credits.phone.events,
                (unsigned long)credits.phone.packets, (unsigned long)credits.phone.max_active_gap_ms);
        } else if (row == 4) {
            write("[LINKS] airpods_handle=0x%04x airpods_local_role=%u phone_handle=0x%04x phone_local_role=%u\n",
                (unsigned)credits.airpods_handle, (unsigned)credits.airpods_local_role,
                (unsigned)credits.phone_handle, (unsigned)credits.phone_local_role);
        } else if (row == 6) {
            write("[FLUSH] desired_ms=%u confirmed_ms=%u pending=%u failed=%u status=%u\n",
                credits.media_flush_desired_ms,credits.media_flush_confirmed_ms,
                credits.media_flush_pending,credits.media_flush_failed,credits.media_flush_status);
        } else {
            write("[PACKET] requested=0x%04x normal=0x%04x desired=0x%04x confirmed=0x%04x pending=%u failed=%u status=%u\n",
                credits.media_packet_requested,credits.media_packet_normal,
                credits.media_packet_desired,credits.media_packet_confirmed,
                credits.media_packet_pending,credits.media_packet_failed,credits.media_packet_status);
        }
    }
}

void aacp_mic_dec_wake_worker(void) {
    __sev();
}

#if AIRPODS_LEGACY_PHONE_RELAY
void phone_worker_wake(void) { __sev(); }
#endif

static void codec_core_entry(void) {
    bool safe = flash_safe_execute_core_init();
    atomic_store_explicit(&codec_core_state, safe ? 1u : 2u, memory_order_release);
    __sev();
    for (;;) {
        if (!safe) { __wfe(); continue; }
#if AIRPODS_LEGACY_PHONE_RELAY
        if (phone_worker_step()) continue;
#endif
        if (!aacp_mic_dec_worker_step()) __wfe();
    }
}

static bool codec_core_start(void) {
    if (!flash_safe_execute_core_init()) return false;
    multicore_launch_core1_with_stack(codec_core_entry, codec_stack, sizeof(codec_stack));
    absolute_time_t deadline = make_timeout_time_ms(1000);
    unsigned state;
    while ((state = atomic_load_explicit(&codec_core_state, memory_order_acquire)) == 0 &&
           !time_reached(deadline)) tight_loop_contents();
    return state == 1;
}


static bool __no_inline_not_in_flash_func(get_bootsel_button)() {
    const uint CS_PIN_INDEX = 1;

    // Must disable interrupts, as interrupt handlers may be in flash, and we
    // are about to temporarily disable flash access!
    uint32_t flags = save_and_disable_interrupts();

    // Set chip select to Hi-Z
    hw_write_masked(&ioqspi_hw->io[CS_PIN_INDEX].ctrl,
                    GPIO_OVERRIDE_LOW << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);

    // Note we can't call into any sleep functions in flash right now
    for (volatile int i = 0; i < 1000; ++i);

    // The HI GPIO registers in SIO can observe and control the 6 QSPI pins.
    // Note the button pulls the pin *low* when pressed.
#if PICO_RP2040
    #define CS_BIT (1u << 1)
#else
    #define CS_BIT SIO_GPIO_HI_IN_QSPI_CSN_BITS
#endif
    bool button_state = !(sio_hw->gpio_hi_in & CS_BIT);

    // Need to restore the state of chip select, else we are going to have a
    // bad time when we return to code in flash!
    hw_write_masked(&ioqspi_hw->io[CS_PIN_INDEX].ctrl,
                    GPIO_OVERRIDE_NORMAL << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);

    restore_interrupts(flags);

    return button_state;
}

// Keep Bluetooth actions in thread context with its async lock held.
static atomic_bool btn_single_pending;
static atomic_bool btn_double_pending;
static atomic_bool btn_long_pending;
#if AIRPODS_LEGACY_PHONE_RELAY
static atomic_bool btn_phone_pending;
#endif

void on_single_press(void){
    atomic_store(&btn_single_pending, true);
}

void on_double_press(void){
    atomic_store(&btn_double_pending, true);
}

void on_long_press(void){
    atomic_store(&btn_long_pending, true);
}

// Runs in main-loop (thread) context.
static void process_button_actions(void){
    async_context_t *ctx = cyw43_arch_async_context();

#if AIRPODS_LEGACY_PHONE_RELAY
    if (atomic_exchange(&btn_phone_pending, false)) {
        runtime_watch_set(WATCH_BUTTON_ACTION_LOCK);
        async_context_acquire_lock_blocking(ctx);
        runtime_watch_set(WATCH_BUTTON_ACTION);
        bt_hci_phone_pairing_start();
        runtime_watch_set(WATCH_BUTTON_ACTION_UNLOCK);
        async_context_release_lock(ctx);
    }
#endif

    if (atomic_exchange(&btn_single_pending, false)) {
        runtime_watch_set(WATCH_BUTTON_ACTION_LOCK);
        async_context_acquire_lock_blocking(ctx);
        runtime_watch_set(WATCH_BUTTON_ACTION);
        const uint8_t *peer = (const uint8_t *)get_device_addr();
        if (peer && (peer[0] || peer[1] || peer[2] || peer[3] || peer[4] || peer[5])) {
            if (aacp_takeover_request(peer))
                a2dp_source_reconnect();
        } else {
            gap_start_scanning();
        }
        runtime_watch_set(WATCH_BUTTON_ACTION_UNLOCK);
        async_context_release_lock(ctx);
    }

    if (atomic_exchange(&btn_double_pending, false)) {
        runtime_watch_set(WATCH_BUTTON_ACTION_LOCK);
        async_context_acquire_lock_blocking(ctx);
        runtime_watch_set(WATCH_BUTTON_ACTION);
        (void)dongle_playback_game_toggle();
        runtime_watch_set(WATCH_BUTTON_ACTION_UNLOCK);
        async_context_release_lock(ctx);
    }

    if (atomic_exchange(&btn_long_pending, false)) {
        runtime_watch_set(WATCH_BUTTON_ACTION_LOCK);
        async_context_acquire_lock_blocking(ctx);
        runtime_watch_set(WATCH_BUTTON_ACTION);
        avdtp_disconnect_and_scan();
        runtime_watch_set(WATCH_BUTTON_ACTION_UNLOCK);
        async_context_release_lock(ctx);
    }
}

// ---------- parameters ----------
#define DEBOUNCE_US          5000          // 5 ms
#define SHORT_PRESS_MIN_US  100000         // 100 ms
#define LONG_PRESS_MIN_US  1000000         // 1  s

// ---------- state ----------
static bool     debounced_state  = false;   // last stable level
static uint64_t last_edge_us     = 0;       // last time level changed
static uint64_t press_start_us   = 0;       // when current press began
static button_gesture_t button_gesture;

static void __no_inline_not_in_flash_func(read_bootsel)(void *value) {
    runtime_watch_set(WATCH_BOOTSEL_READ);
    *(bool *)value = get_bootsel_button();
    runtime_watch_set(WATCH_BOOTSEL_EXIT);
}

// BOOTSEL temporarily disconnects QSPI; pause core1 before sampling it.
void check_bootsel_state(void)
{
    bool raw;
    runtime_watch_set(WATCH_BOOTSEL_ENTER);
    if (flash_safe_execute(read_bootsel, &raw, 1) != PICO_OK) return;
    runtime_watch_set(WATCH_BUTTON);
    uint64_t now = time_us_64();

    // --- debounce ---
    if (raw != debounced_state) {
        if (now - last_edge_us >= DEBOUNCE_US) {
            debounced_state = raw;
            last_edge_us = now;

            if (debounced_state) {              // -------- press --------
                press_start_us = now;
            } else {                            // -------- release ------
                uint64_t press_len = now - press_start_us;

                // classify type of this press
                if (press_len >= 3000000u) {
#if AIRPODS_LEGACY_PHONE_RELAY
                    atomic_store(&btn_phone_pending, true);
#endif
                    // This hold stays reserved even when phone pairing is disabled.
                    button_gesture.pending = false;
                } else if (press_len >= LONG_PRESS_MIN_US) {
                    on_long_press();
                    button_gesture.pending = false;
                } else if (press_len >= SHORT_PRESS_MIN_US) {
                    button_gesture_event_t event = button_gesture_release(&button_gesture, now);
                    if (event == BUTTON_GESTURE_SINGLE) on_single_press();
                    else if (event == BUTTON_GESTURE_DOUBLE) on_double_press();
                }
            }
        }
    }

    // Let a held second press cancel a pending tap before the timeout fires.
    if (!debounced_state && button_gesture_poll(&button_gesture, now) == BUTTON_GESTURE_SINGLE) on_single_press();
}


#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
__not_in_flash("usb_timer_callback")
#endif
bool usb_timer_callback(repeating_timer_t *rt){
    hw_set_bits(&watchdog_hw->scratch[0],RUNTIME_WATCH_USB);
    uint32_t started = time_us_32();
    tinyusb_task();
    // Apply newly opened endpoints before the next START-relative timer deadline.
    rt->delay_us = -(int64_t)tinyusb_service_interval_us();
    realtime_metric_record(&usb_service_metric, started, time_us_32(), REALTIME_USB_SERVICE_BUDGET_US);
    hw_clear_bits(&watchdog_hw->scratch[0],RUNTIME_WATCH_USB);
    return true;
}

static void ble_diagnostics_task(diagnostic_write_t write) {
    static uint32_t last_ms;
    static ble_scan_stats_t current;
    static uint32_t last_accepted, last_malformed, last_evicted, last_pauses = UINT32_MAX;
    static bool last_requested;
    static uint8_t last_window;
    uint32_t now = btstack_run_loop_get_time_ms();
    if ((uint32_t)(now - last_ms) < 5000u) return;
    last_ms = now;
    ble_scan_get_stats(&current);
    if (current.accepted == last_accepted && current.malformed == last_malformed &&
        current.evicted == last_evicted && current.pause_reasons == last_pauses &&
        current.scan_requested == last_requested && current.window_units == last_window) return;
    write("[BLE] requested=%u paused=%lu cached=%u reports=%lu malformed=%lu evicted=%lu window_units=%u\n",
           current.scan_requested, (unsigned long)current.pause_reasons, current.cache_count,
           (unsigned long)current.accepted, (unsigned long)current.malformed,
           (unsigned long)current.evicted, current.window_units);
    last_window = current.window_units;
    last_accepted = current.accepted;
    last_malformed = current.malformed;
    last_evicted = current.evicted;
    last_pauses = current.pause_reasons;
    last_requested = current.scan_requested;
}

// The USB service only latches requests. Each main-loop pass may format one
// bounded record, keeping the Bluetooth lock available between records.
static bool diagnostic_report_row(char command, unsigned row, diagnostic_write_t write) {
    if (command == 'r') {
        if (row == 4) usb_media_delivery_report(write);
        else if (row == 5) dongle_case_finder_report(write);
        else aacp_route_history_report(write, row);
        return row == 5;
    }
    if (command == 'w') {
        realtime_work_print(write, row);
        return row == (AIRPODS_HEAD_TRACKING ? 11 : 9);
    }
    if (row == 0) ble_diagnostics_task(write);
    else if (row <= 8) realtime_metrics_print(write, row - 1);
#if AIRPODS_LEGACY_PHONE_RELAY
    else if (row == 9) phone_sink_report(write);
    else if (row == 10) phone_call_report(write);
#else
    else if (row == 9) write("[PHONE_RATE] ms=%lu codec=0 packets=0 payload_bytes=0 media_bytes=0 decoded_frames=0\n",
                             (unsigned long)btstack_run_loop_get_time_ms());
    else if (row == 10) write("[CALL] acl=%04x sco=%04x codec=0 requested=0 ready=0 rx=0 tx=0 malformed=0 bad=0 mic_frames=0\n",
                              (unsigned)HCI_CON_HANDLE_INVALID, (unsigned)HCI_CON_HANDLE_INVALID);
#endif
    else if (row <= 12) bt_volume_report(write, row - 11);
    else aacp_routing_report(write);
    return row == 13;
}

#if AIRPODS_LEGACY_PHONE_RELAY
static bool benchmark_idle(void) {
    tinyusb_task();
    sleep_ms(1);
    return true;
}
#endif

// Manual volume history: callbacks only store words; main drains one short row
// after earlier CDC output, preserving the existing bounded USB drain.
enum { VOLUME_CONSOLE_OFF, VOLUME_CONSOLE_ARM_REPLY, VOLUME_CONSOLE_ARMED,
       VOLUME_CONSOLE_DUMP_HEADER, VOLUME_CONSOLE_DUMP_ROWS };
typedef struct {
    uint32_t terminal_generation, started_ms;
    uint8_t mode;
} volume_trace_console_t;

static void volume_trace_console_poll(volume_trace_console_t *state, uint32_t now_ms) {
    uint8_t request = debug_cdc_take_volume_trace_request();
    if (!request && state->mode == VOLUME_CONSOLE_OFF) return;
    uint32_t generation = debug_cdc_terminal_generation();
    if (!debug_cdc_terminal_connected() ||
        (state->mode != VOLUME_CONSOLE_OFF && state->terminal_generation != generation)) {
        (void)bt_volume_trace_control(false);
        state->mode = VOLUME_CONSOLE_OFF;
        return;
    }
    if (request == DEBUG_CDC_VOLUME_TRACE_ARM) {
        (void)bt_volume_trace_control(true);
        state->terminal_generation = generation;
        state->started_ms = now_ms;
        state->mode = VOLUME_CONSOLE_ARM_REPLY;
    } else if (request == DEBUG_CDC_VOLUME_TRACE_DUMP) {
        (void)bt_volume_trace_control(false);
        state->terminal_generation = generation;
        state->mode = VOLUME_CONSOLE_DUMP_HEADER;
    } else if ((state->mode == VOLUME_CONSOLE_ARMED || state->mode == VOLUME_CONSOLE_ARM_REPLY) &&
               (uint32_t)(now_ms - state->started_ms) >= 60000u) {
        (void)bt_volume_trace_control(false);
        state->mode = VOLUME_CONSOLE_OFF;
    }
    if (state->mode == VOLUME_CONSOLE_OFF || state->mode == VOLUME_CONSOLE_ARMED ||
        debug_cdc_output_pending()) return;
    if (state->mode == VOLUME_CONSOLE_ARM_REPLY) {
        printf("[VOLTRACE] armed 60s v=1\n");
        state->mode = VOLUME_CONSOLE_ARMED;
    } else if (state->mode == VOLUME_CONSOLE_DUMP_HEADER) {
        printf("[VOLTRACE] v=1 total=%lu\n", (unsigned long)bt_volume_trace_control(false));
        state->mode = VOLUME_CONSOLE_DUMP_ROWS;
    } else {
        uint32_t words[4];
        if (bt_volume_trace_take(words))
            printf("[VOLTRACE] %08lx %08lx %08lx %08lx\n", (unsigned long)words[0],
                (unsigned long)words[1], (unsigned long)words[2], (unsigned long)words[3]);
        else {
            printf("[VOLTRACE] end\n");
            state->mode = VOLUME_CONSOLE_OFF;
        }
    }
}

// Runtime BOOTSEL is deliberately separate from the physical button gestures.
typedef struct {
    uint32_t requested_ms;
    uint32_t terminal_generation;
    bool pending;
} bootsel_request_t;

bool dongle_audio_busy(void) {
    return check_is_streaming() || get_usb_streaming() || usb_mic_requested() || phone_sink_active() || phone_sink_start_pending() ||
        phone_call_active() || aacp_mic_requested() || aacp_mic_active() ||
        dongle_playback_transitioning();
}

// Called with the Bluetooth context locked. No waits or TinyUSB calls here:
// the USB IRQ drains the acceptance reply while normal main-loop work continues.
static bool bootsel_request_poll(bootsel_request_t *state, uint32_t now_ms) {
    bool requested = debug_cdc_take_bootsel_request();
    if (!state->pending && !requested) return false;
    if (!debug_cdc_terminal_connected()) {
        state->pending = false;
        return false;
    }
    uint32_t generation = debug_cdc_terminal_generation();
    if (state->pending && state->terminal_generation != generation) {
        state->pending = false;
        return false;
    }
    if (!state->pending) {
        state->pending = true;
        state->requested_ms = now_ms;
        state->terminal_generation = generation;
        printf("[BOOTSEL] ready\n");
        return false;
    }
    uint32_t elapsed = now_ms - state->requested_ms;
    if (elapsed < 20u || (elapsed < 100u && debug_cdc_output_pending())) return false;
    state->pending = false;
    return true;
}

// Outside the Bluetooth lock and USB IRQ. The explicit update interrupts audio;
// the SDK resets the whole chip, including core 1, before entering the boot ROM.
static void bootsel_enter_if_current(uint32_t generation) {
    uint32_t irq = save_and_disable_interrupts();
    bool connected = debug_cdc_terminal_connected() &&
        debug_cdc_terminal_generation() == generation;
    if (connected) reset_usb_boot(0, 0);
    restore_interrupts(irq);
}

static const char pairing_storage_status[] =
    "[STORAGE] Pairing data unavailable. USB recovery only. Send bootsel to update.";

static bool pairing_storage_report(char command, unsigned row, diagnostic_write_t write) {
    (void)command;
    (void)row;
    write("%s\n", pairing_storage_status);
    return true;
}

static void require_pairing_storage(void) {
    uint8_t slot = read_uint8_last_flash();
    if (slot == 1 || slot == 2) {
        printf("init slot is %u\n", (unsigned)slot);
        return;
    }

    // Unknown or unreadable TLV. Leave every bond intact and keep the normal
    // USB boot-ROM request available without starting Bluetooth services.
    cyw43_arch_deinit();
    bootsel_request_t bootsel = {0};
    uint32_t reported_generation = UINT32_MAX;
    while (true) {
        tinyusb_task();
        uint32_t generation = debug_cdc_terminal_generation();
        if (debug_cdc_report_ready()) {
            debug_cdc_report_poll(pairing_storage_report);
            reported_generation = generation;
        } else if (debug_cdc_terminal_connected() && generation != reported_generation &&
                   !debug_cdc_output_pending()) {
            puts(pairing_storage_status);
            reported_generation = generation;
        }
        if (bootsel_request_poll(&bootsel, to_ms_since_boot(get_absolute_time())))
            bootsel_enter_if_current(bootsel.terminal_generation);
        sleep_ms(1);
    }
}

int main() {

    vreg_set_voltage(VREG_VOLTAGE_1_20);
    sleep_ms(100);
    set_sys_clock_khz(250000, true);

    // stdio: UART stdout is disabled at the CMake level (pico_enable_stdio_uart 0)
    // because its blocking writes from IRQs / the BTstack run loop stalled audio.
    // All printf() goes into the CDC ring only (non-blocking producer).
    stdio_init_all();
    debug_cdc_init();   // route printf() into the CDC ring from the very start
                        // (drained over USB once tusb is up and a terminal opens)

    if(watchdog_enable_caused_reboot() &&
       (watchdog_hw->scratch[0]&0xffff0000u)==RUNTIME_WATCH_MAGIC) {
        printf("[HANG] state=%08lx checkpoint_us=%lu cfsr=%08lx hfsr=%08lx\n",
            (unsigned long)watchdog_hw->scratch[0],(unsigned long)watchdog_hw->scratch[1],
            (unsigned long)watchdog_hw->scratch[2],(unsigned long)watchdog_hw->scratch[3]);
    }
    // Scratch 4..7 belong to SDK reboot/BOOTSEL handling.
    for(unsigned i=0;i<4;++i)watchdog_hw->scratch[i]=0;
    runtime_watch_set(WATCH_BOOT);

    if (!codec_core_start()) {
        printf("Codec core flash coordination unavailable\n");
        return 1;
    }

    // Distinguish watchdog resets from clean power-on boots in the debug log.
    if (watchdog_enable_caused_reboot()) {
        printf("!!! BOOT REASON: WATCHDOG RESET (previous run hung)\n");
    } else if (watchdog_caused_reboot()) {
        printf("boot reason: requested watchdog reboot\n");
    } else {
        printf("boot reason: normal power-on/reset\n");
    }

    // Initialize the PCM queue before USB can deliver audio.
    audio_slot_queue_init();
    tinyusb_main();

#if AIRPODS_LEGACY_PHONE_RELAY
    phone_benchmark_result_t phone_benchmark;
    bool lhdc_ready = phone_benchmark_lhdc(time_us_32, benchmark_idle, &phone_benchmark);
    printf("[PHONE] LHDC benchmark: enabled=%u frames=%lu max_us=%lu cleanup=%u\n",
           lhdc_ready, (unsigned long)phone_benchmark.frames,
           (unsigned long)phone_benchmark.max_decode_us, phone_benchmark.cleanup);
    if (!phone_benchmark.cleanup) {
        printf("Phone decoder did not detach; Bluetooth startup cancelled\n");
        return 1;
    }
#endif

    printf("init ctw43.\n");

    // initialize CYW43 driver
    // Keep radio SPI independent of the inherited CPU overclock.
    uint32_t radio_divider256 = radio_clock_divider256(clock_get_hz(clk_sys));
    cyw43_set_pio_clkdiv_int_frac8(radio_divider256 >> 8, (uint8_t)radio_divider256);
#if AIRPODS_EXPERIMENTAL_RADIO0076
    radio0076_begin();
#endif
    if (cyw43_arch_init()) {
        printf("cyw43_arch_init() failed.\n");
        return -1;
    }
#if AIRPODS_EXPERIMENTAL_RADIO0076
    if (!radio0076_start()) {
        printf("Experimental .0076 startup failed: %s\n", radio0076_error());
        cyw43_arch_deinit();
        return -1;
    }
#endif
    set_led_mode_off();

    require_pairing_storage();

    // Cover HCI startup too.
    watchdog_enable(8000, true);
    if (btstack_main(0, NULL) != 0) {
        printf("Bluetooth audio services unavailable\n");
        return 1;
    }
    async_context_t *startup_context = cyw43_arch_async_context();
#if AIRPODS_LEGACY_PHONE_RELAY
    async_context_acquire_lock_blocking(startup_context);
    bool controls_ready = phone_control_init();
    async_context_release_lock(startup_context);
    if (!controls_ready) {
        printf("Phone controls unavailable\n");
        return 1;
    }
#endif
    sleep_ms(200);
    install_bluetooth_irq_measurement((async_context_threadsafe_background_t *)startup_context);

    static repeating_timer_t usb_timer;
    // NEGATIVE interval (hard period): fire every 500us measured from the
    // previous START, so tinyusb_task() runs at a steady cadence regardless of
    // how long each call takes. USB audio is isochronous — the OUT endpoint
    // must be serviced on a fixed rhythm or samples drift/underrun.
    if (!add_repeating_timer_us(-(int64_t)REALTIME_USB_SERVICE_BUDGET_US, usb_timer_callback, NULL, &usb_timer)) {
        printf("USB service timer unavailable\n");
        return 1;
    }

    mic_decoder_lifecycle_t decoder = {0};
    bootsel_request_t bootsel = {0};
    volume_trace_console_t volume_console = {0};
    uint32_t button_sample_ms = to_ms_since_boot(get_absolute_time());
    while (1) {
        runtime_watch_set(WATCH_LOOP);
        if(!(watchdog_hw->scratch[0]&RUNTIME_WATCH_FAULT))watchdog_update();
        uint32_t now_ms = to_ms_since_boot(get_absolute_time());
        runtime_watch_set(WATCH_BUTTON_ACTIONS);
        process_button_actions();

        bool mic_wanted;
        async_context_t *ctx = cyw43_arch_async_context();
        runtime_watch_set(WATCH_LOCK);
        uint32_t lock_started = time_us_32();
        async_context_acquire_lock_blocking(ctx);
        uint32_t bluetooth_started = time_us_32();
        realtime_metric_record(&bluetooth_lock_metric, lock_started, bluetooth_started, UINT32_MAX);
        dongle_playback_encode_complete();
        // Serialize SDK flash lockout with Bluetooth's interrupt-driven TLV writes.
        if ((uint32_t)(now_ms - button_sample_ms) >= 20u) {
            runtime_watch_set(WATCH_BUTTON);
            button_sample_ms = now_ms;
            check_bootsel_state();
        }
        runtime_watch_set(WATCH_HCI);
        bt_hci_phone_poll();
#if AIRPODS_LEGACY_PHONE_RELAY
        phone_call_poll();
        usb_audio_set_route(get_a2dp_connected_flag(), phone_sink_usb_exclusion_requested() ||
                                                     phone_call_usb_exclusion_requested());
#else
        usb_audio_set_route(get_a2dp_connected_flag(), false);
#endif
        // Retire updater storage on observed audio intent before codec preparation.
        // The later RPC poll still handles commands, transport changes and leases.
        airpods_update_poll();
        runtime_watch_set(WATCH_MIC);
        if (aacp_mic_update_owner(usb_mic_take_request(&mic_wanted))) {
            // Preserve coalesced close/open revisions even when the final request stays true.
            mic_decoder_lifecycle_request(&decoder, aacp_mic_requested(), aacp_mic_dec_ready());
        }
        // Finish at most one already-overdue pair before the general control
        // pass. Release the Bluetooth lock throughout both encoder calls.
        if (dongle_playback_prepare_duplex_pair()) {
            realtime_metric_record(&bluetooth_main_metric, bluetooth_started, time_us_32(), UINT32_MAX);
            runtime_watch_set(WATCH_UNLOCK);
            async_context_release_lock(ctx);
            run_prepared_encoder();
            runtime_watch_set(WATCH_LOCK);
            lock_started = time_us_32();
            async_context_acquire_lock_blocking(ctx);
            bluetooth_started = time_us_32();
            realtime_metric_record(&bluetooth_lock_metric, lock_started, bluetooth_started, UINT32_MAX);
            dongle_playback_encode_complete();
            now_ms = to_ms_since_boot(get_absolute_time());
        }
        // The idle microphone decoder is too large to retain during a phone
        // session. Core 1 detaches it before core 0 frees its allocations.
        mic_decoder_lifecycle_release(&decoder,
            phone_sink_connected() && !aacp_mic_requested() && !aacp_mic_active());
#if AIRPODS_LEGACY_PHONE_RELAY
        if (aacp_mic_requested() && phone_sink_connected())
            phone_sink_yield();
        runtime_watch_set(WATCH_PHONE);
        if (!decoder.releasing) phone_sink_poll();
#endif
        ble_scan_set_runtime_pauses(!usb_host_active() && !phone_sink_connected() && !dongle_finder_active(),
                                    aacp_mic_requested() || aacp_mic_active(), dongle_playback_defer_scan(),
                                    dongle_playback_narrow_scan());
        // Keep decoder allocation in thread context and serialize malloc with
        // Bluetooth encoder callbacks. The USB service timer remains active.
        bool phone_released = true;
#if AIRPODS_LEGACY_PHONE_RELAY
        phone_released = phone_sink_decoder_released();
#endif
        mic_decoder_prepare_t prepared = mic_decoder_lifecycle_prepare(&decoder,
            aacp_mic_requested(), phone_released);
        if (prepared == MIC_DECODER_FAILED) printf("Microphone decoder unavailable; reopen recording to retry\n");
        aacp_mic_dec_poll();
        bool measuring = dongle_playback_probe_armed();
        if (measuring) dongle_playback_probe_phase(DONGLE_PLAYBACK_WORK_CONTROL);
        runtime_watch_set(WATCH_CONTROL);
        tinyusb_control_task();
        bt_volume_poll();
        if (prepared == MIC_DECODER_READY && aacp_mic_requested()) {
            ble_scan_set_paused(BLE_SCAN_PAUSE_MIC, true);
            aacp_mic_start();
        }
        runtime_watch_set(WATCH_AACP);
        aacp_poll();
        dongle_control_poll();
        runtime_watch_set(WATCH_RPC);
        dongle_rpc_poll();
        debug_cdc_process_update();
        if (measuring) dongle_playback_probe_phase(DONGLE_PLAYBACK_WORK_NONE);
        // The SDK dispatches queued Bluetooth callbacks on outermost unlock.
        // Give an already-ready can-send a turn before evaluating recovery.
        if (dongle_playback_usb_grant_due(bluetooth_started)) {
            async_context_release_lock(ctx);
            async_context_acquire_lock_blocking(ctx);
        }
        runtime_watch_set(WATCH_FEATURES);
        dongle_features_poll();
#if AIRPODS_LEGACY_PHONE_RELAY
        phone_control_poll();
#endif
        if (debug_cdc_report_ready()) {
            if (measuring) dongle_playback_probe_phase(DONGLE_PLAYBACK_WORK_CDC);
            debug_cdc_report_poll(diagnostic_report_row);
            if (measuring) dongle_playback_probe_phase(DONGLE_PLAYBACK_WORK_NONE);
        }
        volume_trace_console_poll(&volume_console, now_ms);
        bool enter_bootsel = bootsel_request_poll(&bootsel, now_ms);
        // Snapshot under the Bluetooth lock; USB ingress keeps running in its IRQ.
        bool fully_idle = !dongle_audio_busy() &&
            !decoder.start_pending && !decoder.releasing && !debug_cdc_terminal_connected();
        bool duplex_due = dongle_playback_usb_duplex_due();
        realtime_metric_record(&bluetooth_main_metric, bluetooth_started, time_us_32(), UINT32_MAX);
        runtime_watch_set(WATCH_UNLOCK);
        async_context_release_lock(ctx);
        if (enter_bootsel) bootsel_enter_if_current(bootsel.terminal_generation);
        // Unlock can deliver can-send after this pass has already checked playback.
        // Prepare at most one overdue duplex unit before the normal encode/idle step.
        if (dongle_playback_take_usb_send_wake()) {
            async_context_acquire_lock_blocking(ctx);
            dongle_playback_encode_due();
            async_context_release_lock(ctx);
        }
        run_prepared_encoder();
        runtime_watch_set(WATCH_IDLE);
        uint32_t idle_us = realtime_loop_idle_us(bluetooth_started, time_us_32(), fully_idle);
        if (duplex_due && idle_us > 250u) idle_us = 250u;
        if (idle_us) sleep_us(idle_us);
    }

}

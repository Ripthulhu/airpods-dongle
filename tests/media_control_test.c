// SPDX-License-Identifier: GPL-3.0-only
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "tusb.h"
#include "../src/tinyusb/media_control.h"
#include "../src/tinyusb/motion_usb.h"

void dongle_control_available(bool available) { (void)available; }
void dongle_rpc_available(bool available) { (void)available; }
uint16_t dongle_rpc_get(uint8_t *buffer, uint16_t size) { (void)buffer; (void)size; return 0; }
void dongle_rpc_set(const uint8_t *buffer, uint16_t size) { (void)buffer; (void)size; }
uint16_t dongle_control_get(uint8_t *buffer, uint16_t size) { (void)buffer; (void)size; return 0; }
void dongle_control_set(const uint8_t *buffer, uint16_t size) { (void)buffer; (void)size; }

static bool ready = true;
static bool reject_report;
static bool cancel_during_report;
static uint16_t reports[128];
static unsigned count;
static unsigned ready_queries;
static uint32_t test_time_us;
static bool transfer_pending;
static uint8_t transfer_report[3];
static bool audio_available=true;
static bool streaming = true, owned = true, mic, call_mic;
static uint32_t visit, capture;
static uint32_t controls_epoch, avrcp_epoch;
uint32_t bt_volume_channel_epoch(void) {return avrcp_epoch;}
uint32_t aacp_media_controls_epoch(void) {return controls_epoch;}
uint32_t aacp_audio_ownership_epoch(void) { return visit; }
uint32_t usb_mic_request_generation(void) { return capture; }
bool get_usb_streaming(void) { return streaming; }
bool usb_mic_requested(void) { return mic; }
bool aacp_mic_requested(void) { return call_mic; }
bool aacp_audio_owned(void) { return owned; }
static uint8_t motion_rate;
static unsigned motion_reports;
static unsigned motion_completions;
void usb_motion_completed(void) { ++motion_completions; }
bool usb_audio_available(void) { return audio_available; }
void usb_motion_reset(void) { motion_rate = 0; }
void usb_motion_set_rate(uint8_t rate) { motion_rate = rate; }
uint8_t usb_motion_rate(void) { return motion_rate; }
void usb_motion_task(void) {
    if (motion_rate && ready) ++motion_reports;
}
void tud_hid_report_complete_cb(uint8_t, uint8_t const *, uint16_t);
void tud_hid_report_failed_cb(uint8_t, hid_report_type_t, uint8_t const *, uint16_t);
void tud_hid_set_report_cb(uint8_t, uint8_t, hid_report_type_t, uint8_t const *, uint16_t);
uint32_t time_us_32(void) { return test_time_us; }

bool tud_hid_ready(void) { ready_queries++; return ready; }
bool tud_hid_report(uint8_t report_id, const void *report, uint16_t length) {
    assert(report_id == 1 && length == 2 && ready);
    if (reject_report) return false;
    const uint8_t *bytes = report;
    assert(count < sizeof(reports) / sizeof(reports[0]));
    reports[count++] = bytes[0] | (uint16_t)(bytes[1] << 8);
    transfer_report[0] = report_id;
    transfer_report[1] = bytes[0];
    transfer_report[2] = bytes[1];
    transfer_pending = true;
    ready = false;
    if (cancel_during_report) usb_media_cancel_automatic();
    return true;
}
uint16_t tud_hid_get_report_cb(uint8_t, uint8_t, hid_report_type_t, uint8_t *, uint16_t);

static void complete_transfer(bool success) {
    if (transfer_pending) {
        transfer_pending = false;
        if (success) tud_hid_report_complete_cb(0, transfer_report, sizeof(transfer_report));
        else tud_hid_report_failed_cb(0, HID_REPORT_TYPE_INPUT, transfer_report, 0);
    }
    ready = true;
}
static void tick(void) { complete_transfer(true); usb_media_task(); }

static void fresh_host(void) {
    usb_media_set_available(false);
    assert(!(usb_media_generation() & 1u));
    usb_media_set_available(true);
    assert(usb_media_generation() & 1u);
    reject_report = false;
    cancel_during_report = false;
    transfer_pending = false;
    count = 0;
    tick();
    assert(count == 1 && reports[0] == 0);
    complete_transfer(true);
    count = 0;
}

static char delivery[144];
static int delivery_write(const char *format, ...) {
    va_list args;
    va_start(args, format);
    int n = vsnprintf(delivery, sizeof(delivery), format, args);
    va_end(args);
    assert(n > 0 && (size_t)n < sizeof(delivery));
    return n;
}

static void check_delivery(unsigned play, unsigned pause, unsigned toggle,
                           unsigned toggle_pause, unsigned last, unsigned last_us) {
    char expected[sizeof(delivery)];
    snprintf(expected, sizeof(expected),
             "[HID] play=%u pause=%u toggle=%u toggle_pause=%u last=%u last_us=%u\n",
             play, pause, toggle, toggle_pause, last, last_us);
    usb_media_delivery_report(delivery_write);
    assert(!strcmp(delivery, expected));
}

static void test_media_delivery(void) {
    fresh_host();
    assert(usb_media_enqueue(USB_MEDIA_SHARED_PAUSE));
    assert(usb_media_enqueue(USB_MEDIA_SHARED_PLAY));
    // An idle host must never see a toggle for either shared intent. A
    // cancellation of a takeover or wear command doesn't cancel this press.
    streaming = false;
    usb_media_cancel_pause();
    usb_media_cancel_automatic();
    reject_report = true;
    tick();
    assert(!count);
    reject_report = false;
    tick();
    assert(count == 1 && reports[0] == 0xb1);
    const uint8_t other[] = {1, 0xb0, 0};
    tud_hid_report_complete_cb(0, other, sizeof(other));
    tud_hid_report_complete_cb(1, transfer_report, sizeof(transfer_report));
    check_delivery(0, 0, 0, 0, 0, 0);
    test_time_us = 101;
    complete_transfer(true);
    tud_hid_report_complete_cb(0, transfer_report, sizeof(transfer_report));
    check_delivery(0, 1, 0, 0, 0xb1, 101);
    tick(); tick();
    assert(count == 3 && !reports[1] && reports[2] == 0xb0);
    test_time_us = 105;
    ++controls_epoch;
    ++visit; // A submitted press still completes and needs a release.
    tick(); tick();
    assert(count == 4 && !reports[3]);
    check_delivery(1, 1, 0, 0, 0xb0, 105);
    streaming = true;
    assert(usb_media_enqueue(USB_MEDIA_PAUSE));
    test_time_us = 110;
    tick(); tick();
    check_delivery(1, 1, 1, 1, 0xcd, 110);
    assert(usb_media_enqueue(USB_MEDIA_PLAY));
    test_time_us = 115;
    tick(); tick();
    check_delivery(1, 1, 2, 1, 0xcd, 115);

    // Unacknowledged, failed, and reset transfers are not deliveries.
    assert(usb_media_enqueue(USB_MEDIA_SHARED_PLAY));
    tick(); complete_transfer(false); tick(); tick();
    assert(usb_media_enqueue(USB_MEDIA_SHARED_PAUSE));
    tick();
    usb_media_set_available(false);
    complete_transfer(true);
    check_delivery(1, 1, 2, 1, 0xcd, 115);
    fresh_host();
    test_time_us = 120;
    assert(usb_media_enqueue(USB_MEDIA_PAUSE_ONLY));
    tick(); tick();
    assert(usb_media_enqueue(USB_MEDIA_AUTO_PLAY));
    tick(); usb_media_cancel_automatic(); tick();
    check_delivery(2, 2, 2, 1, 0xb0, 120);
    assert(!usb_media_pause_sent() && !usb_media_play_sent());
    usb_media_set_available(false);
    complete_transfer(true);
    test_time_us = count = 0;
}

static void test_shared_press_lifetime(void) {
    const enum usb_media_command commands[] = {USB_MEDIA_SHARED_PLAY, USB_MEDIA_SHARED_PAUSE};
    for (unsigned i = 0; i < 2; ++i) {
        fresh_host();
        mic = true;
        assert(!usb_media_enqueue(commands[i]));
        mic = false;
        call_mic = true;
        assert(!usb_media_enqueue(commands[i]));
        call_mic = false;
        tick();
        assert(!count);
        for (unsigned change = 0; change < 8; ++change) {
            fresh_host();
            test_time_us = UINT32_MAX - 100u;
            assert(usb_media_enqueue(commands[i]));
            reject_report = true;
            tick();
            assert(!count);
            reject_report = false;
            switch (change) {
                case 0: test_time_us += 499999u; break;
                case 1: test_time_us += 500000u; break;
                case 2: ++controls_epoch; break;
                case 3: ++visit; break;
                case 4: capture += 2; break;
                case 5: mic = true; break;
                case 6: owned = false; break;
                case 7: audio_available = false; break;
            }
            tick();
            mic = false;
            owned = audio_available = true;
            tick(); tick();
            if (change) assert(!count);
            else assert(count == 2 && reports[0] == (i ? 0xb1 : 0xb0) && !reports[1]);
        }
    }
    test_time_us = 0;
}

static void test_shared_motion_interface(void) {
    fresh_host();
    uint8_t rate = 100;
    audio_available = false;
    tud_hid_set_report_cb(0, USB_MOTION_RATE_ID, HID_REPORT_TYPE_FEATURE, &rate, 1);
    assert(motion_rate == 0);
    audio_available = true;
    tud_hid_set_report_cb(0, 2, HID_REPORT_TYPE_FEATURE, &rate, 1);
    assert(motion_rate == 0);
    tud_hid_set_report_cb(0, USB_MOTION_RATE_ID, HID_REPORT_TYPE_FEATURE, &rate, 1);
    assert(motion_rate == 100);
    uint8_t padded_rate[63] = {50};
    tud_hid_set_report_cb(0, USB_MOTION_RATE_ID, HID_REPORT_TYPE_FEATURE, padded_rate, sizeof(padded_rate));
    assert(motion_rate == 50);
    rate = 0;
    assert(tud_hid_get_report_cb(0, USB_MOTION_RATE_ID, HID_REPORT_TYPE_FEATURE, &rate, 1) == 1);
    assert(rate == 50 && motion_reports == 0);
    assert(usb_media_enqueue(USB_MEDIA_PREVIOUS));
    tick(); // Press.
    tick(); // Release.
    assert(count == 2 && reports[0] == 0xb6 && reports[1] == 0 && motion_reports == 0);
    tick(); // Motion can use the endpoint once media is done.
    assert(motion_reports == 1);
    uint8_t motion_id = USB_MOTION_INPUT_ID;
    tud_hid_report_failed_cb(0, HID_REPORT_TYPE_INPUT, &motion_id, 0);
    uint8_t motion_report[USB_MOTION_SIZE + 1] = {USB_MOTION_INPUT_ID};
    tud_hid_report_complete_cb(1, motion_report, sizeof(motion_report));
    tud_hid_report_complete_cb(0, motion_report, sizeof(motion_report) - 1);
    assert(motion_completions == 0);
    tud_hid_report_complete_cb(0, motion_report, sizeof(motion_report));
    assert(motion_completions == 1);
    tick();
    assert(count == 2 && motion_reports == 2);
}

static void test_media_deadline_wrap(void) {
    // At the deadline the automatic command expires, but a manual track key survives.
    for (unsigned expired = 0; expired <= 1; ++expired) {
        fresh_host();
        test_time_us = UINT32_MAX - 100u;
        uint32_t played = usb_media_play_sent();
        assert(usb_media_enqueue(USB_MEDIA_AUTO_PLAY));
        assert(usb_media_enqueue(USB_MEDIA_PREVIOUS));
        ready = false;
        usb_media_task();
        assert(!count);
        test_time_us += 4999999u + expired;
        tick(); tick(); tick(); tick();
        assert(count == (expired ? 2 : 4));
        if (!expired) assert(reports[0] == 0xb0 && !reports[1]);
        assert(reports[count-2] == 0xb6 && !reports[count-1]);
        assert(usb_media_play_sent() == played + !expired);
    }
    test_time_us = 0;
}

static void test_delegated_previous(void) {
    fresh_host();
    uint32_t generation=usb_media_generation();
    assert(!usb_media_enqueue_stem_previous(generation+2,capture,100));
    assert(!usb_media_enqueue_stem_previous(generation,capture+2,100));
    assert(!usb_media_enqueue_stem_previous(generation,capture,0));
    mic=true;assert(!usb_media_enqueue_stem_previous(generation,capture,100));mic=false;
    tick();assert(!count);
    for(unsigned change=0;change<5;change++) {
        fresh_host();test_time_us=UINT32_MAX-100u;
        assert(usb_media_enqueue_stem_previous(usb_media_generation(),capture,10));
        ready=false;usb_media_task();
        switch(change) {
            case 0: test_time_us+=9999;break;
            case 1: test_time_us+=10000;break;
            case 2: ++controls_epoch;break;
            case 3: capture+=2;break;
            case 4: mic=true;break;
        }
        tick();mic=false;++controls_epoch;tick();
        if(!change)assert(count==2 && reports[0]==0xb6 && !reports[1]);
        else assert(!count);
    }
    test_time_us=0;
}

static void test_failed_release_is_retried(void) {
    fresh_host();
    assert(usb_media_enqueue(USB_MEDIA_NEXT));
    assert(usb_media_enqueue(USB_MEDIA_NEXT));
    tick();
    tick();
    assert(count == 2 && reports[0] == 0xb5 && reports[1] == 0);
    for (unsigned i = 0; i < 2; ++i) {
        complete_transfer(false);
        usb_media_task();
        assert(count == 3 + i && reports[count - 1] == 0);
    }
    tick();
    tick();
    assert(count == 6 && reports[4] == 0xb5 && reports[5] == 0);
}

static void test_automatic_pause_is_not_a_toggle(void) {
    fresh_host();
    assert(usb_media_enqueue(USB_MEDIA_PAUSE_ONLY));tick();tick();
    assert(count==2 && reports[0]==0xb1 && reports[1]==0);
    // Repeated ownership loss still emits Pause, including when the host is already paused.
    assert(usb_media_enqueue(USB_MEDIA_PAUSE_ONLY));tick();tick();
    assert(count==4 && reports[2]==0xb1 && reports[3]==0);
    assert(usb_media_enqueue(USB_MEDIA_PAUSE));tick();tick();
    assert(usb_media_enqueue(USB_MEDIA_PLAY));tick();tick();
    assert(count==8 && reports[4]==0xcd && reports[6]==0xcd); // Intentional stems retain their toggle.
    fresh_host();assert(usb_media_enqueue(USB_MEDIA_PAUSE_ONLY));
    reject_report=true;tick();assert(!count);
    reject_report=false;tick();tick();assert(count==2 && reports[0]==0xb1 && reports[1]==0);
    fresh_host();assert(usb_media_enqueue(USB_MEDIA_PAUSE_ONLY));usb_media_set_available(false);
    usb_media_set_available(true);tick();tick();assert(count==1 && reports[0]==0);
    fresh_host();
    assert(usb_media_enqueue(USB_MEDIA_PAUSE_ONLY));
    assert(usb_media_enqueue(USB_MEDIA_PLAY));ready=false;
    usb_media_task();assert(!count);
    usb_media_cancel_pause();tick();tick();
    assert(count==2 && reports[0]==0xcd && reports[1]==0); // Return takeover discards only the obsolete automatic Pause.
    fresh_host();test_time_us=UINT32_MAX-100u;
    assert(usb_media_enqueue(USB_MEDIA_PAUSE_ONLY));test_time_us+=5000000u;tick();assert(!count);
    fresh_host();assert(usb_media_enqueue(USB_MEDIA_PAUSE_ONLY));tick();assert(reports[0]==0xb1);
    usb_media_cancel_pause();tick();assert(count==2 && reports[1]==0); // An accepted press still receives its release.
    usb_media_set_available(false);
}

static void test_fast_handoff(void) {
    // AVRCP can reconnect without an AACP handoff or USB re-enumeration.
    fresh_host();
    assert(usb_media_enqueue(USB_MEDIA_PLAY));
    assert(usb_media_enqueue(USB_MEDIA_PLAY));
    assert(usb_media_enqueue(USB_MEDIA_SHARED_PLAY));
    assert(usb_media_enqueue(USB_MEDIA_NEXT));
    assert(usb_media_enqueue_stem_previous(usb_media_generation(),capture,100));
    tick(); ++avrcp_epoch;
    tick(); tick(); tick(); tick();
    // Release the submitted key. A delegated AACP press is independent of AVRCP.
    assert(count==4 && reports[0]==0xcd && !reports[1] && reports[2]==0xb6 && !reports[3]);
    fresh_host();
    assert(usb_media_enqueue(USB_MEDIA_NEXT));
    ++controls_epoch; // Control handoff can precede the audio ownership edge.
    tick();assert(!count);
    // The relay can take over before USB re-enumerates. A press already sent
    // must still receive its key-up, while a second queued press is retired.
    fresh_host();
    assert(usb_media_enqueue(USB_MEDIA_PLAY) && usb_media_enqueue(USB_MEDIA_NEXT));
    tick();audio_available=false;tick();tick();audio_available=true;tick();
    assert(count==2 && reports[0]==0xcd && !reports[1]);
    for (unsigned change=0; change<2; ++change) {
        fresh_host();
        assert(usb_media_enqueue(USB_MEDIA_AUTO_PLAY));
        assert(usb_media_enqueue(USB_MEDIA_AUTO_PAUSE));
        assert(usb_media_enqueue(USB_MEDIA_NEXT));
        if (change) ++visit;
        else capture+=2;
        tick();tick();tick();
        if (change) assert(!count);
        else assert(count==2 && reports[0]==0xb5 && !reports[1]);

        fresh_host();
        uint32_t receipt=usb_media_pause_sent();
        assert(usb_media_enqueue(USB_MEDIA_AUTO_PAUSE));
        tick();assert(count==1 && reports[0]==0xb1);
        if (change) ++visit;
        else capture+=2;
        tick();assert(count==2 && !reports[1] && usb_media_pause_sent()==receipt);
        assert(usb_media_enqueue(USB_MEDIA_AUTO_PAUSE));
        tick();tick();assert(usb_media_pause_sent()==receipt+1);
    }
}

static void test_automatic_media_completion(void) {
    // The USB service can process interface changes before draining queued media keys.
    fresh_host();
    assert(usb_media_enqueue(USB_MEDIA_AUTO_PAUSE));
    streaming=false;tick();assert(!count);
    assert(usb_media_enqueue(USB_MEDIA_AUTO_PLAY));
    tick();tick();assert(count==2 && reports[0]==0xb0);
    streaming=true;
    for (unsigned i=0;i<2;++i) {
        fresh_host();
        assert(usb_media_enqueue(USB_MEDIA_AUTO_PAUSE));
        assert(usb_media_enqueue(USB_MEDIA_AUTO_PLAY));
        assert(usb_media_enqueue(USB_MEDIA_PAUSE_ONLY));
        mic=i==0;owned=i==0;
        tick();tick();tick();assert(count==2 && reports[0]==0xb1);
        mic=false;owned=true;
    }
    const enum usb_media_command commands[]={USB_MEDIA_AUTO_PAUSE,USB_MEDIA_AUTO_PLAY};
    const uint16_t usages[]={0xb1,0xb0};
    for(unsigned i=0;i<2;++i) {
        fresh_host();test_time_us=100;
        uint32_t paused=usb_media_pause_sent(),played=usb_media_play_sent();
        assert(usb_media_enqueue(commands[i]));
        reject_report=true;tick();
        assert(!count && usb_media_pause_sent()==paused && usb_media_play_sent()==played);
        reject_report=false;tick();
        assert(count==1 && reports[0]==usages[i]);
        assert(usb_media_pause_sent()==paused && usb_media_play_sent()==played);
        uint8_t saved[3];memcpy(saved,transfer_report,sizeof(saved));
        uint8_t other[]={1,(uint8_t)usages[1-i],0};
        tud_hid_report_complete_cb(0,other,3);
        assert(usb_media_pause_sent()==paused && usb_media_play_sent()==played);
        complete_transfer(true);
        assert(usb_media_pause_sent()==paused+(i==0) && usb_media_play_sent()==played+(i==1));
        tud_hid_report_complete_cb(0,saved,3);
        assert(usb_media_pause_sent()==paused+(i==0) && usb_media_play_sent()==played+(i==1));
        usb_media_task();assert(count==2 && reports[1]==0);tick();

        // Failed, cancelled or reset transfers cannot authorize automatic resume.
        fresh_host();paused=usb_media_pause_sent();played=usb_media_play_sent();
        assert(usb_media_enqueue(commands[i]));tick();complete_transfer(false);usb_media_task();
        assert(usb_media_pause_sent()==paused && usb_media_play_sent()==played && reports[1]==0);tick();
        assert(usb_media_enqueue(commands[i]));tick();usb_media_cancel_automatic();complete_transfer(true);usb_media_task();
        assert(usb_media_pause_sent()==paused && usb_media_play_sent()==played && reports[3]==0);tick();
        assert(usb_media_enqueue(commands[i]));tick();memcpy(saved,transfer_report,sizeof(saved));
        usb_media_set_available(false);usb_media_set_available(true);
        tud_hid_report_complete_cb(0,saved,3);
        assert(usb_media_pause_sent()==paused && usb_media_play_sent()==played);
        transfer_pending=false;tick();complete_transfer(true);
        assert(usb_media_enqueue(commands[i]));tick();complete_transfer(true);usb_media_task();tick();
        assert(usb_media_pause_sent()==paused+(i==0) && usb_media_play_sent()==played+(i==1));

        // Cancellation racing report submission keeps the queued epoch, not its replacement.
        fresh_host();paused=usb_media_pause_sent();played=usb_media_play_sent();
        assert(usb_media_enqueue(commands[i]));cancel_during_report=true;tick();cancel_during_report=false;
        complete_transfer(true);usb_media_task();tick();
        assert(usb_media_pause_sent()==paused && usb_media_play_sent()==played);

        fresh_host();test_time_us=UINT32_MAX-100u;
        paused=usb_media_pause_sent();played=usb_media_play_sent();
        assert(usb_media_enqueue(commands[i]));test_time_us+=5000000u;tick();
        assert(!count && usb_media_pause_sent()==paused && usb_media_play_sent()==played);
    }

    // Cancelling automatic intent preserves stem toggles, track changes and takeover pauses.
    fresh_host();uint32_t paused=usb_media_pause_sent(),played=usb_media_play_sent();
    assert(usb_media_enqueue(USB_MEDIA_AUTO_PAUSE));assert(usb_media_enqueue(USB_MEDIA_AUTO_PLAY));
    assert(usb_media_enqueue(USB_MEDIA_PAUSE_ONLY));
    assert(usb_media_enqueue(USB_MEDIA_PREVIOUS));assert(usb_media_enqueue(USB_MEDIA_NEXT));
    assert(usb_media_enqueue(USB_MEDIA_PLAY));usb_media_cancel_automatic();
    for(unsigned i=0;i<8;++i)tick();
    assert(count==8 && reports[0]==0xb1 && reports[2]==0xb6 && reports[4]==0xb5 && reports[6]==0xcd);
    assert(usb_media_pause_sent()==paused && usb_media_play_sent()==played);

    // Takeover has its original independent epoch and never credits a wear Pause.
    fresh_host();paused=usb_media_pause_sent();played=usb_media_play_sent();
    assert(usb_media_enqueue(USB_MEDIA_PAUSE_ONLY));tick();tick();
    assert(count==2 && reports[0]==0xb1 && usb_media_pause_sent()==paused && usb_media_play_sent()==played);
    assert(usb_media_enqueue(USB_MEDIA_PAUSE_ONLY));
    assert(usb_media_enqueue(USB_MEDIA_AUTO_PAUSE));usb_media_cancel_pause();tick();
    assert(count==3 && reports[2]==0xb1);
    usb_media_cancel_pause();complete_transfer(true);usb_media_task();tick();
    assert(count==4 && reports[3]==0 && usb_media_pause_sent()==paused+1);
    assert(usb_media_enqueue(USB_MEDIA_AUTO_PLAY));usb_media_cancel_pause();tick();tick();
    assert(count==6 && reports[4]==0xb0 && usb_media_play_sent()==played+1);
    usb_media_set_available(false);
}

int main(void) {
    assert(!usb_media_enqueue(USB_MEDIA_PLAY));
    test_media_delivery();
    usb_media_set_available(true);
    tick();
    assert(count == 1 && reports[0] == 0);
    unsigned queries = ready_queries;
    for (unsigned i = 0; i < 2000; ++i) tick();
    assert(ready_queries == queries && count == 1); // idle ticks do not poll the endpoint
    assert(!usb_media_enqueue((enum usb_media_command)99));
    assert(usb_media_enqueue(USB_MEDIA_PLAY));
    tick();
    assert(reports[1] == 0xcd);
    usb_media_task();
    assert(count == 2); // endpoint busy: never overwrite a press with its release
    tick();
    assert(reports[2] == 0);

    for (unsigned i = 0; i < 8; ++i) assert(usb_media_enqueue(USB_MEDIA_NEXT));
    assert(!usb_media_enqueue(USB_MEDIA_PAUSE));
    for (unsigned i = 0; i < 16; ++i) tick();
    for (unsigned i = 3; i < 19; i += 2) {
        assert(reports[i] == 0xb5 && reports[i + 1] == 0);
    }
    assert(usb_media_enqueue(USB_MEDIA_PAUSE));
    tick();
    assert(reports[count - 1] == 0xcd);
    assert(usb_media_enqueue(USB_MEDIA_STOP));
    unsigned before = count;
    usb_media_set_available(false);
    assert(!usb_media_enqueue(USB_MEDIA_PLAY));
    tick();
    assert(count == before);
    usb_media_set_available(true);
    tick();
    assert(count == before + 1 && reports[count - 1] == 0);
    tick();
    assert(count == before + 1); // queued pre-suspend Stop was discarded

    assert(usb_media_enqueue(USB_MEDIA_PREVIOUS));
    reject_report = true;
    tick();
    assert(count == before + 1);
    reject_report = false;
    tick();
    assert(reports[count - 1] == 0xb6); // rejected transfer retained the event
    uint8_t report[2];
    assert(tud_hid_get_report_cb(0, 1, HID_REPORT_TYPE_INPUT, report, 2) == 2);
    assert(report[0] == 0xb6 && report[1] == 0);
    assert(tud_hid_get_report_cb(1, 0, HID_REPORT_TYPE_INPUT, report, 2) == 0);
    assert(tud_hid_get_report_cb(0, 0, HID_REPORT_TYPE_OUTPUT, report, 2) == 0);
    assert(tud_hid_get_report_cb(0, 0, HID_REPORT_TYPE_INPUT, report, 1) == 0);
    tick();
    assert(reports[count - 1] == 0);
    assert(usb_media_enqueue(USB_MEDIA_STOP));
    tick();
    assert(reports[count - 1] == 0xb7);
    before = count;
    reject_report = true;
    tick();
    assert(count == before); // a failed release must be retried before any next press
    reject_report = false;
    tick();
    assert(reports[count - 1] == 0);
    test_media_deadline_wrap();
    test_shared_press_lifetime();
    test_delegated_previous();
    test_failed_release_is_retried();
    test_automatic_pause_is_not_a_toggle();
    test_automatic_media_completion();
    test_fast_handoff();
    test_shared_motion_interface();
    puts("media controls: bounded queue, ordered releases, absolute Play/Pause completion receipts/epochs/expiry, suspend/reset and retry passed");
}

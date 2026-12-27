// SPDX-License-Identifier: GPL-3.0-only
// Link TinyUSB's real Feature Unit callbacks to the AVRCP controller. A SET
// arrives in the USB timer and can be superseded before the main loop polls.
#define main standalone_volume_suite
#include "playback_volume_test.c"
#undef main

extern void uac_test_init(void);
extern void uac_test_mute(uint8_t value);
extern void uac_test_set(int16_t db256);
extern int16_t uac_test_get(void);
extern unsigned uac_test_notifications(void);
extern void tud_suspend_cb(bool remote_wakeup);
extern void tud_resume_cb(void);

static void setup(uint8_t level) {
    uac_test_init();
    fixture(level,IGNORING_HOST,true);
    tinyusb_control_task();
    assert(uac_test_get()==bt_volume_to_usb(level));
}
static void poll(void) {
    tinyusb_control_task();
    bt_volume_poll();
}
static void tick(unsigned duration) {
    for (unsigned i=0;i<duration;i++) { tinyusb_control_task();advance(1); }
}

static void quiet_handoff(void) {
    // The phone changes gain without a CHANGED on the still-open PC channel.
    for (unsigned edit=0;edit<2;edit++) {
        setup(119);
        assert(uac_test_notifications()==1);
        audio_owned=false;bluetooth_volume_ownership_lost();
        physical=23;tick(1000);
        assert(!queries && !absolute_sets && uac_test_get()==bt_volume_to_usb(119));
        audio_owned=true;connection.wait_to_send=true;tick(200);
        assert(!queries && !absolute_sets);
        connection.wait_to_send=false;
        if (edit) uac_test_set(bt_volume_to_usb(35));
        tick(1000);
        assert(queries==!edit && absolute_sets==edit && physical==(edit?35:23));
        assert(sink_volume.known && uac_test_get()==bt_volume_to_usb(physical));
        assert(uac_test_notifications()==2 && !keys_up && !keys_down);
        changed(15);tick(100);
        assert(uac_test_get()==bt_volume_to_usb(15) && absolute_sets==edit);
    }
}

static void repeated_quiet_handoff(void) {
    enum { DURING_STANDBY, AFTER_RETURN, TIMED_OUT };
    for (unsigned reply=0;reply<=TIMED_OUT;reply++) for (unsigned edit=0;edit<2;edit++) {
        setup(71);
        assert(uac_test_notifications()==1);
        uac_test_mute(1);
        audio_owned=false;bluetooth_volume_ownership_lost();
        physical=119;query_delay=70;audio_owned=true;tick(55);
        assert(queries==1 && interim.pending);
        if (reply==TIMED_OUT) {drop_interim=true;tick(600);drop_interim=false;}
        audio_owned=false;bluetooth_volume_ownership_lost();
        physical=23;
        if (reply==DURING_STANDBY) tick(70);
        audio_owned=true;
        if (edit) uac_test_set(bt_volume_to_usb(35));
        tick(70);
        assert(bt_volume_resume_gain()!=119 && uac_test_get()!=bt_volume_to_usb(119));
        uac_test_mute(0);tick(1000);
        assert(queries==(edit?1u:2u) && absolute_sets==edit && physical==(edit?35:23));
        assert(sink_volume.known && uac_test_get()==bt_volume_to_usb(physical));
        assert(uac_test_notifications()==2 && !keys_up && !keys_down);
    }
}

static void handoff_order(void) {
    enum { ACTIVE, STANDBY, EARLY_RETURN, NO_REPLY };
    for (unsigned route=ACTIVE;route<=NO_REPLY;route++) for(unsigned later=0;later<2;later++) {
        setup(63);
        if (route!=ACTIVE) {audio_owned=false;bluetooth_volume_ownership_lost();}
        query_delay=15;drop_interim=route==NO_REPLY;
        if (!later) uac_test_set(0);
        changed(23);
        if (later) uac_test_set(0);
        poll();poll();
        assert(bt_volume_native_readback_pending() && !usb_volume_relay.host_deferred);
        if (route==EARLY_RETURN) audio_owned=true;
        tick(550);
        if (!audio_owned) assert(physical==23 && !absolute_sets);
        audio_owned=true;tick(50);
        assert(absolute_sets==later && physical==(later?127:23));
        if (route!=NO_REPLY) assert(uac_test_get()==bt_volume_to_usb(physical));
    }
}

static void gesture_on_return(void) {
    // Both ownership edges or a USB resume can precede the next control
    // poll. An old SET cannot win just because the prior gain is unknown.
    enum { RETURN, LOST_ACK, RESUME, STANDBY_RESUME };
    for (unsigned route=RETURN;route<=STANDBY_RESUME;route++)
    for (unsigned early=0;early<2;early++) for (unsigned later=0;later<2;later++) {
        setup(63);
        if (route==RETURN || route==STANDBY_RESUME) {
            audio_owned=false;bluetooth_volume_ownership_lost();
            if (route==RETURN) audio_owned=true;
        }
        if (route==LOST_ACK) {
            drop_ack=true;uac_test_set(bt_volume_to_usb(35));tick(3500);
            assert(!sink_volume.known && !sink_volume.pending);
            drop_ack=ack.pending=false;
        }
        if (route==RESUME || route==STANDBY_RESUME) {tud_suspend_cb(false);tud_resume_cb();}
        unsigned sent=absolute_sets;
        if (!later) uac_test_set(0);
        changed(23);
        if (later) uac_test_set(0);
        if (early) advance(1); // INTERIM arrives before the USB task.
        tick(10);audio_owned=true;tick(50);
        assert(absolute_sets==sent+later && physical==(later?127:23));
        assert(uac_test_get()==bt_volume_to_usb(physical));
    }
}

static void undrained_set_during_ack(void) {
    // A SET already went out. The new INTERIM arrives before its ACK
    // distinguishes a native gesture from an echo of that first SET.
    enum { GESTURE, ECHO, TIMEOUT };
    for (unsigned reply=GESTURE;reply<=TIMEOUT;reply++) for (unsigned later=0;later<2;later++) {
        setup(47);ack_delay=50;uac_test_set(bt_volume_to_usb(80));poll();
        assert(absolute_sets==1 && sink_volume.inflight);
        physical=80;ack_applied=true;
        if (reply==TIMEOUT) ack.pending=false;
        if (!later) uac_test_set(0);
        changed(reply==ECHO ? 80 : 23);
        if (later) uac_test_set(0);
        tick(BT_VOLUME_ACK_MS+100);
        bool apply=later || reply==ECHO;
        assert(absolute_sets==1u+apply && physical==(apply?127:23));
        assert(uac_test_get()==bt_volume_to_usb(physical));
    }
}

static void late_interim_on_resume(void) {
    for (unsigned lost=0;lost<2;lost++) {
        setup(95);ack_delay=150;drop_ack=lost;
        queue_interim(); // Snapshot of 95 taken before the SET.
        uac_test_set(bt_volume_to_usb(35));poll();
        physical=35;ack_applied=true;
        tick(lost ? BT_VOLUME_ACK_MS+1 : 10);
        assert(bt_volume_resume_gain()==UINT8_MAX);
        tud_suspend_cb(false);tud_resume_cb();
        assert(uac_test_get()==bt_volume_to_usb(35));
        uac_test_set(uac_test_get());tick(250);
        assert(physical==35 && absolute_sets==1);
        assert(bt_volume_resume_gain()==(lost?UINT8_MAX:35));
    }
}

static void suspended_set(void) {
    enum { UNDRAINED, WAIT_GRANT, LEASE, BUSY };
    for (unsigned phase=UNDRAINED;phase<=BUSY;phase++) for (unsigned fast=0;fast<2;fast++) {
        setup(23);
        if (phase==WAIT_GRANT) hold_grant=true;
        if (phase==LEASE) (void)acquire_host_authority();
        if (phase==BUSY) bt_busy=true;
        uac_test_set(0);
        if (phase!=UNDRAINED) poll();
        tud_suspend_cb(false);
        if (!fast) tick(40);
        if (phase==WAIT_GRANT) grant_volume();
        bt_busy=hold_grant=false;
        assert(!absolute_sets && sink_volume.known && sink_volume.confirmed==23);
        tud_resume_cb();
        assert(uac_test_get()==bt_volume_to_usb(23));
        uac_test_set(uac_test_get());tick(100);
        assert(physical==23 && !absolute_sets);
    }
    // A native change during a lease still updates the next session's cache.
    setup(87);
    (void)acquire_host_authority();
    changed(23);
    assert(bt_volume_resume_gain()==UINT8_MAX);
    tick(10);
    assert(bt_volume_resume_gain()==23);
    tud_suspend_cb(false);tud_resume_cb();
    assert(uac_test_get()==bt_volume_to_usb(23) && !absolute_sets);
    bluetooth_volume_ownership_lost();
    assert(bt_volume_resume_gain()==UINT8_MAX);
}

static void stale_echo_on_handoff(void) {
    for (unsigned early=0;early<2;early++) {
        setup(63);
        audio_owned=false;bluetooth_volume_ownership_lost();
        uac_test_set(0);
        query_delay=15;changed(23);
        tick(early?5:30); // Read during the wait, or after the discarded SET.
        uac_test_set(uac_test_get());
        tick(30);
        audio_owned=true;tick(50);
        assert(!absolute_sets && physical==23 && uac_test_get()==bt_volume_to_usb(23));
    }
}

static void cached_gain_echo_after_native_change(void) {
    // No earlier host SET: the old USB level was current until CHANGED.
    enum { BEFORE_CHANGE, DURING_WAIT, BEFORE_PUBLICATION, AFTER_PUBLICATION, NO_REPLY, EXPLICIT };
    for (unsigned standby=0;standby<2;standby++) for (unsigned phase=0;phase<=EXPLICIT;phase++) {
        setup(71);
        int16_t old=uac_test_get();
        if (standby) {audio_owned=false;bluetooth_volume_ownership_lost();}
        query_delay=15;drop_interim=phase==NO_REPLY;
        changed(79);
        tick(phase==NO_REPLY ? 550 : phase==BEFORE_PUBLICATION ? 15 : 5);
        if (phase!=BEFORE_CHANGE) assert(uac_test_get()==old);
        if (phase==AFTER_PUBLICATION) {
            audio_owned=true;
            tick(40); // A USB notification can publish 79 before the host echoes 71.
        }
        bool edit=phase==EXPLICIT;
        uac_test_set(edit ? bt_volume_to_usb(63) : old);
        assert(usb_volume_set_revision()==(unsigned)edit);
        tick(40);
        audio_owned=true;tick(100);
        assert(absolute_sets==(unsigned)edit && physical==(edit ? 63 : 79));
        if (phase!=NO_REPLY) assert(uac_test_get()==bt_volume_to_usb(physical));
    }
}

static void echo_window_ends(void) {
    enum { REPEAT, EXPIRED, NEXT_SESSION, NEW_READ, FINER_EDIT };
    for (unsigned phase=0;phase<=FINER_EDIT;phase++) {
        setup(71);
        now=UINT32_MAX-200;query_delay=15;
        changed(79);
        int16_t old=uac_test_get();
        assert(old==bt_volume_to_usb(71));
        if (phase==REPEAT) uac_test_set(old);
        tick(phase==EXPIRED ? 500 : 499);
        if (phase==NEXT_SESSION) {tud_suspend_cb(false);tud_resume_cb();}
        if (phase==NEW_READ) assert(uac_test_get()==bt_volume_to_usb(79));
        // Even a finer dB change that maps to the same AVRCP step is a distinct edit.
        uac_test_set(old+(phase==FINER_EDIT));
        tick(100);
        assert(absolute_sets==(phase!=REPEAT) && physical==(phase==REPEAT ? 79 : 71));
    }
}

static void delayed_echo_notifies_once(void) {
    for (unsigned leased=0;leased<2;leased++) {
        setup(71);
        assert(uac_test_notifications()==1);
        query_delay=15;changed(79);tick(5);
        int16_t old=uac_test_get();
        tick(40);
        assert(uac_test_notifications()==2);
        if (leased) (void)acquire_host_authority();
        for (unsigned i=0;i<10;i++) {
            uac_test_set(old);tick(1);
            assert(uac_test_notifications()==2u+!leased);
        }
        for (unsigned i=0;i<10;i++) {
            int16_t current=uac_test_get();
            assert(current==bt_volume_to_usb(79));
            uac_test_set(current);tick(1);
            assert(uac_test_notifications()==2u+!leased);
        }
        assert(!absolute_sets && !usb_volume_set_revision());
    }
}

static void channel_order(void) {
    for (unsigned later=0;later<2;later++) for (unsigned fast=0;fast<2;fast++) {
        setup(23);
        if (!later) uac_test_set(0);
        bluetooth_volume_connection_changed(0);
        assert(bt_volume_resume_gain()==UINT8_MAX);
        if (later) uac_test_set(0);
        if (!fast) tick(1800);
        bluetooth_volume_connection_changed(7);
        event_epoch(1,AVRCP_CTYPE_RESPONSE_INTERIM,23,1);
        tick(20);
        assert(absolute_sets==later && physical==(later?127:23));
    }
    // Same channel ID, or peer selection first noticed while draining SET.
    for (unsigned changed_peer=0;changed_peer<2;changed_peer++) {
        setup(23);
        uac_test_set(0);
        if (changed_peer) peer[0]=2;
        else bluetooth_volume_connection_changed(7);
        poll();
        if (changed_peer) bluetooth_volume_connection_changed(7);
        event_epoch(1,AVRCP_CTYPE_RESPONSE_INTERIM,23,1);
        tick(20);
        assert(!absolute_sets && physical==23 && uac_test_get()==bt_volume_to_usb(23));
    }
}

static void expiry_from_usb_receipt(void) {
    for (unsigned expire=0;expire<2;expire++) {
        setup(23);
        now=UINT32_MAX-200;
        hold_grant=true;query_delay=450;
        changed(23);
        uint32_t received=now;
        uac_test_set(0);bt_busy=true;tick(4700);
        bt_busy=false;tick(200);
        assert(connection.wait_to_send && usb_volume_relay.host_since==received);
        now=received+BT_VOLUME_REQUEST_MS-(expire?0u:1u);
        grant_volume();tick(100);
        assert(physical==(expire?23:127) && absolute_sets==!expire);
    }
}

int main(void) {
    quiet_handoff();
    repeated_quiet_handoff();
    handoff_order();
    gesture_on_return();
    undrained_set_during_ack();
    late_interim_on_resume();
    stale_echo_on_handoff();
    cached_gain_echo_after_native_change();
    echo_window_ends();
    delayed_echo_notifies_once();
    suspended_set();
    channel_order();
    expiry_from_usb_receipt();
    puts("Linked USB and AVRCP volume ordering, wake cache, channel turnover and request age passed");
    return 0;
}

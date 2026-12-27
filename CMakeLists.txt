cmake_minimum_required(VERSION 3.17)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(PICO_BOARD pico2_w CACHE STRING "Board type")
set(PICOTOOL_FORCE_FETCH_FROM_GIT 1)
set(PICOTOOL_GIT_BRANCH 2041936441b48a3cc53ae3da9e805229fe8f4e18)
include(pico_sdk_import.cmake)
project(airpods_dongle VERSION 0.2.3 LANGUAGES C CXX ASM)
option(AIRPODS_USB_FLOAT "Expose float and integer PCM32 USB input alongside S16 compatibility" ON)
option(AIRPODS_HEAD_TRACKING "Expose the AirPods Pro 3 motion preview over USB HID" OFF)
option(AIRPODS_MIC_QUEUE_TIMING "Trace compressed microphone queue overruns" OFF)
option(AIRPODS_PIXEL_PACKET_PACING "Pace USB AAC-ELD transitions using fixed PCM frames" ON)
option(AIRPODS_USB_ELD_RTP_RESTART "Restart USB AAC-ELD counters after accepted AVDTP Suspend and Start" ON)
option(AIRPODS_USB_EXPLICIT_FEEDBACK "Use asynchronous UAC2 playback with explicit 48 kHz clock feedback" ON)
option(AIRPODS_GAME_MODE_LOW_LATENCY_TRIAL "Use steady Game Mode pacing with 50 Hz head tracking; OFF selects legacy 60 ms / 30 Hz" ON)
option(AIRPODS_LEGACY_PHONE_RELAY "Include Bluetooth phone input codecs, pairing and RFCOMM control" OFF)
option(AIRPODS_ENABLE_BLUETOOTH_CALLS "Experimental HFP/SCO calls; CYW43 firmware can stall (pico-sdk issue 1461)" OFF)
if(AIRPODS_ENABLE_BLUETOOTH_CALLS AND NOT AIRPODS_LEGACY_PHONE_RELAY)
    message(FATAL_ERROR "Bluetooth calls require AIRPODS_LEGACY_PHONE_RELAY")
endif()
option(AIRPODS_EXPERIMENTAL_RADIO0076 "Offline-review .0076 radio preview; not hardware-qualified" OFF)
option(AIRPODS_RADIO_STUDY "Capture CYW43 timing and allow USB-requested clock or retry samples" OFF)
option(AIRPODS_TEST_USB_A2DP_PRIORITY "Radio study B: prioritize ordinary USB stereo on .0076" OFF)
if(AIRPODS_TEST_USB_A2DP_PRIORITY AND NOT AIRPODS_RADIO_STUDY)
    message(FATAL_ERROR "The priority comparison requires AIRPODS_RADIO_STUDY")
endif()
set(AACELD_CBR_BANDWIDTH 20000 CACHE STRING "AAC-ELD CBR bandwidth in Hz; 0 uses FDK automatic selection")
set_property(CACHE AACELD_CBR_BANDWIDTH PROPERTY STRINGS 0 16000 18000 20000)
if(NOT AACELD_CBR_BANDWIDTH MATCHES "^(0|16000|18000|20000)$")
    message(FATAL_ERROR "AACELD_CBR_BANDWIDTH must be 0, 16000, 18000 or 20000")
endif()
pico_sdk_init()

# Bluedroid's product-packing macro deliberately wraps its signed low word.
set_source_files_properties("${PICO_BTSTACK_PATH}/3rd-party/bluedroid/encoder/srce/sbc_packing.c"
    PROPERTIES COMPILE_OPTIONS "-fwrapv")

if(NOT PICO_BOARD STREQUAL "pico2_w")
    message(FATAL_ERROR "Only Pico 2 W is supported; the audio buffers do not fit on RP2040")
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/tools/prepare_sdk.py"
    --sdk "${PICO_SDK_PATH}" --check RESULT_VARIABLE sdk_check)
if(NOT sdk_check EQUAL 0)
    message(FATAL_ERROR "Pinned SDK patches are required; see README.md")
endif()
set(dongle_linker "${CMAKE_CURRENT_BINARY_DIR}/airpods-linker")
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/tools/make_linker.py"
    --sdk "${PICO_SDK_PATH}" --output "${dongle_linker}" RESULT_VARIABLE linker_check)
if(NOT linker_check EQUAL 0)
    message(FATAL_ERROR "The pinned SDK linker layout is required")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_LIST_DIR}/tools/make_linker.py")

set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build static codec libraries" FORCE)
set(BUILD_PROGRAMS OFF CACHE BOOL "No desktop codec tools" FORCE)
add_subdirectory(3rd-party/fdk-aac)
target_compile_definitions(fdk-aac PUBLIC FDK_DONGLE_PCM32=1 PRIVATE FDK_AIRPODS_PROFILE=1)
set(codec_fingerprint "${CMAKE_CURRENT_BINARY_DIR}/codec_fingerprint.c")
set(source_identity "${CMAKE_CURRENT_BINARY_DIR}/source_identity.c")
# Check HEAD on every build, including reuse of a build directory after switching commits.
add_custom_target(airpods_source_stamp
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/tools/codec_probe/stamp.py"
        --source "${CMAKE_CURRENT_LIST_DIR}" --output "${source_identity}"
    BYPRODUCTS "${source_identity}"
    VERBATIM)
add_custom_command(OUTPUT "${codec_fingerprint}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/tools/codec_probe/stamp.py"
        --library "$<TARGET_FILE:fdk-aac>" --output "${codec_fingerprint}"
    DEPENDS fdk-aac "${CMAKE_CURRENT_LIST_DIR}/tools/codec_probe/stamp.py"
    VERBATIM)
set(airpods_project_sources
    src/main.c
    src/pico_w_led.c
    src/slot_storage.c
    src/btstack/btstack_avdtp_source.c
    src/btstack/bluetooth_volume.c
    src/btstack/avrcp_connection.c
    src/btstack/a2dp_codec_configuration.c
    src/btstack/bluetooth_debug_console.c
    src/btstack/btstack_hci.c
    src/btstack/btstack_ble_scan.c
    src/btstack/case_find.c
    src/btstack/btstack_aacp.c
    src/btstack/btstack_att.c
    src/btstack/aacp_mic_dec.c
    src/btstack/dongle_finder.c
    src/btstack/dongle_case_battery.c
    src/tinyusb/uac.c
    src/tinyusb/usb_descriptors.c
    src/tinyusb/debug_cdc.c
    src/tinyusb/media_control.c
    src/tinyusb/dongle_control.c
    src/tinyusb/dongle_rpc.c
    src/tinyusb/dongle_features.c
    src/tinyusb/airpods_update.c
)
if(AIRPODS_LEGACY_PHONE_RELAY)
    file(GLOB lhdc_sources CONFIGURE_DEPENDS "3rd-party/lhdcv5/decoder/*.c")
    add_library(lhdcv5 STATIC 3rd-party/lhdcv5/lhdc48.c ${lhdc_sources})
    target_include_directories(lhdcv5 PUBLIC 3rd-party/lhdcv5
        PRIVATE 3rd-party/lhdcv5/decoder 3rd-party/lhdcv5/port)
    target_compile_options(lhdcv5 PRIVATE -ffp-contract=off)
    target_link_libraries(lhdcv5 PRIVATE pico_stdlib m)
    if(AIRPODS_RADIO_STUDY)
        # Reclaim the LHDC decoder's 644-byte reciprocal cache for tracing.
        target_compile_definitions(lhdcv5 PRIVATE LHDC_DIRECT_RECIPROCAL=1)
    endif()
    set(lhdc_fingerprint "${CMAKE_CURRENT_BINARY_DIR}/lhdc_fingerprint.c")
    add_custom_command(OUTPUT "${lhdc_fingerprint}"
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/tools/codec_probe/stamp.py"
            --label LHDC --library "$<TARGET_FILE:lhdcv5>" --output "${lhdc_fingerprint}"
        DEPENDS lhdcv5 "${CMAKE_CURRENT_LIST_DIR}/tools/codec_probe/stamp.py"
        VERBATIM)
    list(APPEND airpods_project_sources "${lhdc_fingerprint}"
        src/btstack/phone_sink.c
        src/btstack/phone_call.c
        src/btstack/phone_call_audio.c
        src/btstack/phone_control.c
        src/btstack/phone_codec.c
        src/btstack/phone_worker.c
        src/btstack/phone_benchmark.c)
endif()
if(AIRPODS_HEAD_TRACKING)
    list(APPEND airpods_project_sources src/btstack/head_motion.c src/tinyusb/motion_usb.c)
endif()
if(AIRPODS_RADIO_STUDY)
    if(NOT AIRPODS_EXPERIMENTAL_RADIO0076)
        message(FATAL_ERROR "The radio comparison requires the .0076 production radio")
    endif()
    list(APPEND airpods_project_sources src/btstack/radio_study.c)
endif()
# The project's own C is held to the same warning bar as the host tests; SDK, BTstack,
# TinyUSB and 3rd-party sources keep their upstream flags.
set(airpods_project_warning_flags -Wall -Wextra -Werror)
set_source_files_properties(${airpods_project_sources} "${codec_fingerprint}" "${source_identity}"
    PROPERTIES COMPILE_OPTIONS "${airpods_project_warning_flags}")
add_executable(airpods_dongle
    "${codec_fingerprint}"
    "${source_identity}"
    ${airpods_project_sources}
)
add_dependencies(airpods_dongle airpods_source_stamp)
if(AIRPODS_RADIO_STUDY)
    target_compile_definitions(airpods_dongle PRIVATE AIRPODS_RADIO_STUDY=1
        AIRPODS_TEST_USB_A2DP_PRIORITY=$<BOOL:${AIRPODS_TEST_USB_A2DP_PRIORITY}>)
    target_link_options(airpods_dongle PRIVATE -Wl,--wrap=cybt_get_bt_buf_index
        -Wl,--wrap=cyw43_bluetooth_hci_read -Wl,--wrap=cyw43_bluetooth_hci_write)
endif()
target_include_directories(airpods_dongle PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}"
    3rd-party/fdk-aac
)
# FDK's public headers define static helpers (FDK_audio.h) that every includer leaves unused;
# treat them as system headers so the project warning flags judge only project code.
target_include_directories(airpods_dongle SYSTEM PRIVATE
    3rd-party/fdk-aac/libAACdec/include
    3rd-party/fdk-aac/libAACenc/include
    3rd-party/fdk-aac/libSYS/include
)
target_link_libraries(airpods_dongle PRIVATE
    pico_stdlib pico_multicore pico_btstack_ble pico_btstack_classic pico_btstack_cyw43
    pico_cyw43_arch_threadsafe_background pico_btstack_sbc_encoder
    tinyusb_device tinyusb_board fdk-aac
)
if(AIRPODS_LEGACY_PHONE_RELAY)
    target_sources(airpods_dongle PRIVATE 3rd-party/libfreeaptx/freeaptx.c)
    target_include_directories(airpods_dongle PRIVATE 3rd-party/libfreeaptx)
    target_link_libraries(airpods_dongle PRIVATE pico_btstack_sbc_decoder lhdcv5)
    target_link_options(airpods_dongle PRIVATE "-Wl,--undefined=airpods_lhdc_fingerprint"
        "-Wl,--undefined=airpods_phone_worker_storage_bytes")
endif()
if(AIRPODS_EXPERIMENTAL_RADIO0076)
    set(radio0076_dir "${CMAKE_CURRENT_LIST_DIR}/src/radio0076")
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/tools/check_radio0076.py"
        RESULT_VARIABLE radio0076_check)
    if(NOT radio0076_check EQUAL 0)
        message(FATAL_ERROR "Frozen .0076 inputs failed identity checks")
    endif()
    target_sources(airpods_dongle PRIVATE
        "${radio0076_dir}/radio0076.c" "${radio0076_dir}/hci_gate.c" "${radio0076_dir}/readback.c"
        "${radio0076_dir}/preboot_patch.c" "${radio0076_dir}/calibration.c"
        "${radio0076_dir}/shared_bridge.c")
    set_source_files_properties("${radio0076_dir}/radio0076.c" "${radio0076_dir}/hci_gate.c"
        "${radio0076_dir}/readback.c" "${radio0076_dir}/preboot_patch.c" "${radio0076_dir}/calibration.c"
        "${radio0076_dir}/shared_bridge.c" PROPERTIES COMPILE_OPTIONS "${airpods_project_warning_flags}")
    target_include_directories(airpods_dongle BEFORE PRIVATE "${radio0076_dir}"
        "${PICO_SDK_PATH}/src/rp2_common/pico_cyw43_driver/cybt_shared_bus")
    target_compile_definitions(airpods_dongle PRIVATE AIRPODS_EXPERIMENTAL_RADIO0076=1 EXTERNAL_PI_TRANSPORT=1)
    target_link_options(airpods_dongle PRIVATE -Wl,--wrap=cybt_fw_download
        -Wl,--wrap=cyw43_ll_write_backplane_mem -Wl,--wrap=cybt_set_host_ready)
    add_custom_command(TARGET airpods_dongle POST_BUILD
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/tools/check_radio0076.py"
            --elf "$<TARGET_FILE:airpods_dongle>" --nm "${CMAKE_NM}"
        COMMENT "Verifying linked .0076 radio identity before UF2 publication" VERBATIM)
    set_property(TARGET airpods_dongle APPEND PROPERTY LINK_DEPENDS
        "${CMAKE_CURRENT_LIST_DIR}/tools/check_radio0076.py" "${radio0076_dir}/frozen.json")
endif()
pico_enable_stdio_uart(airpods_dongle 0)
target_link_options(airpods_dongle PRIVATE "-Wl,--undefined=airpods_codec_fingerprint")
target_link_options(airpods_dongle PRIVATE "-Wl,--undefined=airpods_source_identity")
target_link_options(airpods_dongle PRIVATE "-Wl,--undefined=airpods_eld_cbr_bandwidth_hz")
target_compile_definitions(airpods_dongle PRIVATE
    $<$<BOOL:${AIRPODS_PIXEL_PACKET_PACING}>:AIRPODS_PIXEL_PACKET_PACING=1>
    $<$<BOOL:${AIRPODS_USB_ELD_RTP_RESTART}>:AIRPODS_USB_ELD_RTP_RESTART=1>
    $<$<BOOL:${AIRPODS_USB_EXPLICIT_FEEDBACK}>:AIRPODS_USB_EXPLICIT_FEEDBACK=1>
    $<$<BOOL:${AIRPODS_GAME_MODE_LOW_LATENCY_TRIAL}>:AIRPODS_GAME_MODE_LOW_LATENCY_TRIAL=1>
    AIRPODS_DONGLE_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    AIRPODS_DONGLE_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    AIRPODS_DONGLE_VERSION_PATCH=${PROJECT_VERSION_PATCH}
    AACELD_CBR_BANDWIDTH=${AACELD_CBR_BANDWIDTH}
    AIRPODS_USB_FLOAT=$<BOOL:${AIRPODS_USB_FLOAT}>
    AIRPODS_HEAD_TRACKING=$<BOOL:${AIRPODS_HEAD_TRACKING}>
    $<$<BOOL:${AIRPODS_MIC_QUEUE_TIMING}>:DONGLE_MIC_QUEUE_TIMING=1>
    AIRPODS_LEGACY_PHONE_RELAY=$<BOOL:${AIRPODS_LEGACY_PHONE_RELAY}>
    AIRPODS_ENABLE_BLUETOOTH_CALLS=$<BOOL:${AIRPODS_ENABLE_BLUETOOTH_CALLS}>
    CYW43_LWIP=0 CYW43_PIO_CLOCK_DIV_DYNAMIC=1 ENABLE_RIJNDAEL_DECRYPT=1 PICO_MALLOC_PANIC=0 PICO_USE_MALLOC_MUTEX=1
    PICO_CORE1_STACK_SIZE=0 PICO_STACK_SIZE=16384 PICO_USE_STACK_GUARDS=1
)
pico_add_linker_script_override_path(airpods_dongle "${dongle_linker}"
    FILES section_heap.incl sections_stack.incl section_end.incl
    default_text_excludes.incl default_rodata_excludes.incl)
pico_set_program_name(airpods_dongle "AirPods Dongle")
# One definition only: two calls put two conflicting -DPICO_PROGRAM_VERSION_STRING on every compile.
if(AIRPODS_EXPERIMENTAL_RADIO0076)
    pico_set_program_version(airpods_dongle "${PROJECT_VERSION}-experimental-radio0076")
else()
    pico_set_program_version(airpods_dongle "${PROJECT_VERSION}")
endif()
pico_init_picotool()
include(tools/codec_probe/publish.cmake)
set(codec_check_command
    "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/tools/codec_probe/run.py"
    --firmware "$<TARGET_FILE:airpods_dongle>" --library "$<TARGET_FILE:fdk-aac>"
    --compiler "${CMAKE_C_COMPILER}" --nm "${CMAKE_NM}"
    --picotool "$<TARGET_FILE:picotool>" --uf2-family "${PICO_PLATFORM}"
    --eld-cbr-bandwidth "${AACELD_CBR_BANDWIDTH}"
    --output "${CMAKE_CURRENT_BINARY_DIR}/codec-probe")
if(AIRPODS_LEGACY_PHONE_RELAY)
    list(APPEND codec_check_command --lhdc-library "$<TARGET_FILE:lhdcv5>")
    set_property(TARGET airpods_dongle APPEND PROPERTY LINK_DEPENDS
        "${CMAKE_CURRENT_LIST_DIR}/tools/codec_probe/lhdc_quality.h"
        "${CMAKE_CURRENT_LIST_DIR}/3rd-party/lhdcv5/lhdc48_bench_fixture.h"
        "${CMAKE_CURRENT_LIST_DIR}/tests/lhdc/music_reference.h")
else()
    list(APPEND codec_check_command --usb-only)
endif()
if(AIRPODS_USB_EXPLICIT_FEEDBACK)
    list(APPEND codec_check_command --usb-explicit-feedback)
endif()
if(AIRPODS_USB_FLOAT)
    list(APPEND codec_check_command --usb-audio float)
else()
    list(APPEND codec_check_command --usb-audio s16)
endif()
if(PICO_RP2350_A2_SUPPORTED)
    list(APPEND codec_check_command --uf2-abs-block)
endif()
airpods_add_checked_outputs(airpods_dongle ${codec_check_command})
set_property(TARGET airpods_dongle APPEND PROPERTY LINK_DEPENDS
    "${CMAKE_CURRENT_LIST_DIR}/tools/codec_probe/run.py"
    "${CMAKE_CURRENT_LIST_DIR}/tools/check_usb_audio.py"
    "${CMAKE_CURRENT_LIST_DIR}/tools/codec_probe/probe.c"
    "${CMAKE_CURRENT_LIST_DIR}/tools/codec_probe/publish.cmake"
    "${CMAKE_CURRENT_LIST_DIR}/tools/codec_probe/profile_checks.h"
    "${CMAKE_CURRENT_LIST_DIR}/tools/codec_probe/startup.c"
    "${CMAKE_CURRENT_LIST_DIR}/tools/codec_probe/probe.ld")
add_custom_target(check_codec_memory COMMAND ${codec_check_command}
    DEPENDS airpods_dongle fdk-aac VERBATIM)
add_custom_target(check_sdk ALL
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/tools/prepare_sdk.py"
        --sdk "${PICO_SDK_PATH}" --check
    VERBATIM)
add_dependencies(airpods_dongle check_sdk)

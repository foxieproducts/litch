get_filename_component(LITCH_SOURCE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
file(GLOB firmware_sources "${LITCH_SOURCE_ROOT}/src/*.cpp")
# Native Kconfig selects the source-built TinyUSB class profile for every
# translation unit.
list(APPEND firmware_sources "${LITCH_SOURCE_ROOT}/src/esp32s3_boot_entry_diagnostic.S")
file(GLOB cortex_sources "${LITCH_SOURCE_ROOT}/lib/cortex/src/*.cpp")
set(sparkfun "${LITCH_SOURCE_ROOT}/lib/SparkFun_Ambient_Light_Sensor_Arduino_Library/src")
file(GLOB sparkfun_sources "${sparkfun}/*.cpp")
set(trace_replay "${LITCH_SOURCE_ROOT}/src/trace_replay.cpp")

idf_component_register(
    SRCS ${firmware_sources} ${cortex_sources} ${sparkfun_sources}
    INCLUDE_DIRS "${LITCH_SOURCE_ROOT}/include"
    PRIV_INCLUDE_DIRS "${LITCH_SOURCE_ROOT}/lib/cortex/include"
        "${LITCH_SOURCE_ROOT}/lib/PCA95x5" "${sparkfun}" "${LITCH_ARDUINO_JSON}/src"
    PRIV_REQUIRES arduino joltwallet__littlefs litch_nimble arduino_tinyusb
        app_update bootloader_support bt esp_driver_gpio esp_driver_ledc
        esp_driver_rmt esp_driver_usb_serial_jtag esp_hal_usb esp_partition esp_pm esp_timer
        mbedtls nvs_flash ulp)

if(NOT EXISTS "${LITCH_ARDUINO_JSON}/src/ArduinoJson.h")
    message(FATAL_ERROR "Set LITCH_ARDUINO_JSON to ArduinoJson 6.21.5 source")
endif()
# The shipping Classic search uses the scalar evaluation path. Both the game
# and the engine must compile with the same search and hardware definitions.
set(product_flags
    -DLITCH_ESP32=1
    -DLITCH_ESP32S3=1
    -DFXC_LOG_RTC_SLOW=1
    -DLITCH_OWNER_PAIRING=1
    -DLITCH_BLE=1
    -DLITCH_BLE_OTA=1
    -DLITCH_TRACE=1
    -DLITCH_RELEASE_PROFILE=1
    -DLITCH_HW_VARIANT_S3=1
    -DLITCH_EDGE_LED_COUNT=32
    -DLITCH_CLASSIC_NNUE=1
    -DLITCH_CLASSIC_SEARCH_1_1=1
    -DLITCH_CLASSIC_REVERSE_FUTILITY=1
    -DLITCH_CLASSIC_QUICK_LEVELS=1
    -DLITCH_CLASSIC_RUST_SEARCH=1
    -DLITCH_CLASSIC_MATE_THREAT=1
)
idf_component_get_property(arduino_target arduino COMPONENT_LIB)
# Arduino supplies its own panic wrapper. Rename that entry in its component
# so the product wrapper can capture first and then preserve Arduino's chain.
target_compile_definitions(${arduino_target} PRIVATE
    __wrap_esp_panic_handler=litch_arduino_panic_handler)
target_compile_definitions(${arduino_target} PUBLIC
    ARDUINO_LITCH_ESP32S3 ARDUINO_USB_MODE=0 ARDUINO_USB_CDC_ON_BOOT=1)
foreach(link_option IN ITEMS
    -Wl,-u,litch_boot_policy_descriptor
    -Wl,--wrap=esp_panic_handler
    -Wl,--wrap=app_main
    -Wl,--wrap=initArduino
    -Wl,--wrap=esp_restart_noos
    -Wl,--wrap=tinyusb_init
    -Wl,--wrap=dcd_event_handler
    -Wl,--wrap=dcd_init
    -Wl,--wrap=dcd_connect
    -Wl,--wrap=tud_disconnect
    -Wl,--wrap=tud_connect
    -Wl,--wrap=tud_mount_cb
    -Wl,--wrap=cdcd_control_xfer_cb
    -Wl,--wrap=dcd_edpt_clear_stall
    -Wl,--wrap=dcd_edpt_xfer
    -Wl,--wrap=dcd_int_enable
    -Wl,--wrap=esp_intr_alloc
    -Wl,--wrap=xQueueGenericSend
    -Wl,--wrap=xQueueGenericSendFromISR
    -Wl,--wrap=esp_partition_read
    -Wl,--wrap=esp_partition_write
    -Wl,--wrap=esp_partition_erase_range
)
    idf_build_set_property(LINK_OPTIONS "${link_option}" APPEND)
endforeach()
target_compile_options(${COMPONENT_LIB} PRIVATE ${product_flags} -fstack-usage
    "-ffile-prefix-map=${LITCH_SOURCE_ROOT}=project"
    "-Wno-error=missing-field-initializers"
    "$<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>")
set_source_files_properties(${sparkfun_sources} PROPERTIES COMPILE_OPTIONS "-Wno-error=type-limits")
set_source_files_properties("${trace_replay}" PROPERTIES COMPILE_OPTIONS "-Wno-error=format-truncation")
# Arduino's Esp.cpp includes GCC-sensitive SDK register aggregate definitions.
target_compile_options("${arduino_target}" PRIVATE "-Wno-error=missing-field-initializers")
target_compile_options("${arduino_target}" PRIVATE
    "-ffile-prefix-map=${LITCH_ARDUINO_COMPONENT}=arduino")
idf_component_get_property(littlefs_target joltwallet__littlefs COMPONENT_LIB)
target_compile_options("${littlefs_target}" PRIVATE
    "-ffile-prefix-map=${LITCH_LITTLEFS_COMPONENT}=littlefs")
idf_component_get_property(nimble_target litch_nimble COMPONENT_LIB)
target_link_libraries("${nimble_target}" PRIVATE idf::arduino)

set(BUILD_TESTING OFF)
add_subdirectory("${LITCH_SOURCE_ROOT}/lib/litch-max" "${CMAKE_CURRENT_BINARY_DIR}/litch-max")
target_compile_options(litch_max PRIVATE ${product_flags} -fstack-usage
    "-ffile-prefix-map=${LITCH_SOURCE_ROOT}=project"
    "$<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>")
target_link_libraries(litch_max PRIVATE idf::freertos)
target_link_libraries(${COMPONENT_LIB} PRIVATE litch_max::litch_max)

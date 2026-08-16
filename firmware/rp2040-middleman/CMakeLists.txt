cmake_minimum_required(VERSION 3.13)

set(PICO_BOARD pico CACHE STRING "Board type")

include(pico_sdk_import.cmake)

project(mouse_middleman C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

add_subdirectory(lib/Pico-PIO-USB)

add_executable(mouse_middleman
    src/main.c
    src/usb_descriptors.c
    ${PICO_TINYUSB_PATH}/src/portable/raspberrypi/pio_usb/dcd_pio_usb.c
    ${PICO_TINYUSB_PATH}/src/portable/raspberrypi/pio_usb/hcd_pio_usb.c
)

target_compile_definitions(mouse_middleman PRIVATE PIO_USB_USE_TINYUSB)

target_include_directories(mouse_middleman PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/src
)

target_link_libraries(mouse_middleman PRIVATE
    pico_stdlib
    pico_multicore
    pico_unique_id
    hardware_sync
    pico_pio_usb
    tinyusb_device
    tinyusb_host
)

target_compile_options(mouse_middleman PRIVATE -Wall -Wextra)
target_link_options(mouse_middleman PRIVATE -Xlinker --print-memory-usage)

pico_add_extra_outputs(mouse_middleman)

# Alternate host backend: MAX3421E USB host shield over SPI instead of
# PIO-USB — see src/max3421_board.h for the pinout. Shares main.c/
# usb_descriptors.c (gated on MOUSE_MIDDLEMAN_HOST_MAX3421) so the transform
# pipeline and HID report parsing stay identical to the PIO-USB build; only
# the rhport1 host controller differs. Kept as a separate target so the
# confirmed-working PIO-USB firmware above is untouched while this is
# brought up.
add_executable(mouse_middleman_max3421
    src/main.c
    src/usb_descriptors.c
    src/max3421_board.c
    ${PICO_TINYUSB_PATH}/src/portable/analog/max3421/hcd_max3421.c
)

target_compile_definitions(mouse_middleman_max3421 PRIVATE MOUSE_MIDDLEMAN_HOST_MAX3421=1)

target_include_directories(mouse_middleman_max3421 PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/src
)

target_link_libraries(mouse_middleman_max3421 PRIVATE
    pico_stdlib
    pico_multicore
    pico_unique_id
    hardware_sync
    hardware_spi
    tinyusb_device
    tinyusb_host
)

target_compile_options(mouse_middleman_max3421 PRIVATE -Wall -Wextra)
target_link_options(mouse_middleman_max3421 PRIVATE -Xlinker --print-memory-usage)

pico_add_extra_outputs(mouse_middleman_max3421)

# Minimal bring-up test: native USB device only (LED blink + CDC "alive"
# ping), no host stack at all — isolates "does this RP2040 board boot and
# enumerate over USB" from anything in the MAX3421E host-shield bring-up.
add_executable(mouse_middleman_bare
    src/bare_main.c
    src/usb_descriptors.c
)

target_compile_definitions(mouse_middleman_bare PRIVATE MOUSE_MIDDLEMAN_BARE=1)

target_include_directories(mouse_middleman_bare PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/src
)

target_link_libraries(mouse_middleman_bare PRIVATE
    pico_stdlib
    pico_unique_id
    hardware_sync
    tinyusb_device
)

target_compile_options(mouse_middleman_bare PRIVATE -Wall -Wextra)
target_link_options(mouse_middleman_bare PRIVATE -Xlinker --print-memory-usage)

pico_add_extra_outputs(mouse_middleman_bare)

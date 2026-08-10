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

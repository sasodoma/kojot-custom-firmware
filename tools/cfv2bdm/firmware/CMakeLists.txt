cmake_minimum_required(VERSION 3.13)
include(pico_sdk_import.cmake)
project(pico_cfv2bdm C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

add_executable(pico_cfv2bdm main.c bdm.c ezport.c usb_descriptors.c)
pico_generate_pio_header(pico_cfv2bdm ${CMAKE_CURRENT_LIST_DIR}/cfv2bdm.pio)
target_include_directories(pico_cfv2bdm PRIVATE ${CMAKE_CURRENT_LIST_DIR})
target_compile_options(pico_cfv2bdm PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(pico_cfv2bdm PRIVATE
    pico_stdlib pico_unique_id tinyusb_device tinyusb_board
    hardware_pio hardware_pwm hardware_spi)
pico_add_extra_outputs(pico_cfv2bdm)

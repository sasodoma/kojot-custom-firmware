cmake_minimum_required(VERSION 3.13)
include(pico_sdk_import.cmake)
project(pico_cfv1bdm C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

add_executable(pico_cfv1bdm main.c bdm1.c usb_descriptors.c)
pico_generate_pio_header(pico_cfv1bdm ${CMAKE_CURRENT_LIST_DIR}/cfv1bdm.pio)
target_include_directories(pico_cfv1bdm PRIVATE ${CMAKE_CURRENT_LIST_DIR})
target_compile_options(pico_cfv1bdm PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(pico_cfv1bdm PRIVATE
    pico_stdlib pico_unique_id tinyusb_device tinyusb_board hardware_pio)
pico_add_extra_outputs(pico_cfv1bdm)

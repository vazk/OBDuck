# ESP-IDF application: the GV6 font spike (rollout/execution/gv6-font-spike.md).
#
# TEST EQUIPMENT, NOT A PRODUCT, like the protocol bench. It runs on the Gauge board, draws
# digits with LVGL 9's Tiny TTF and with bitmap fonts, prints one block of measurements on the
# console, and does nothing else: no radio, no USB product protocol, no provisioning.
#
# It shares the Gauge's partition table, so flashing it leaves the provisioning and display
# slots alone, and it borrows fw_gauge's panel bring-up (main/display/panel.cpp) by path rather
# than copying it. It needs the fonts tools/fonts/measure_fonts.py --spike-assets writes; see
# main/CMakeLists.txt.
#
# Build it into a directory whose name starts with fw_gauge, so tools/flash_board.py knows which
# board it is for:
#
#   idf.py -C tools/fonts/spike -B build/fw_gauge_font_spike -DSDKCONFIG=$PWD/build/fw_gauge_font_spike/sdkconfig -DIDF_TARGET=esp32s3 build

cmake_minimum_required(VERSION 3.16)

# Only main and its dependency closure.
set(COMPONENTS main)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(obduck_font_spike)

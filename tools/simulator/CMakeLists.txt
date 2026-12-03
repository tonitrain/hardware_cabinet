cmake_minimum_required(VERSION 3.16)
project(cabinet_simulator LANGUAGES C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(LVGL_DIR "" CACHE PATH "Path to an LVGL 9.2.x source tree")
if(NOT EXISTS "${LVGL_DIR}/lvgl.h")
    message(FATAL_ERROR "Set -DLVGL_DIR=/path/to/lvgl-9.2.2")
endif()
find_package(SDL2 CONFIG REQUIRED)
find_package(ZLIB REQUIRED)
set(LV_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h")
set(LV_CONF_BUILD_DISABLE_EXAMPLES ON)
set(LV_CONF_BUILD_DISABLE_DEMOS ON)
set(LV_CONF_BUILD_DISABLE_THORVG_INTERNAL ON)
add_subdirectory("${LVGL_DIR}" lvgl EXCLUDE_FROM_ALL)
target_link_libraries(lvgl PUBLIC SDL2::SDL2)
set(core "${CMAKE_CURRENT_SOURCE_DIR}/../../main")
add_library(cabinet_ui STATIC
    ${core}/pcb.c ${core}/pcb_json.c ${core}/pcb_store.c
    ${core}/pcb_zip.c ${core}/pcb_gerber.c ${core}/pcb_probe.c ${core}/pcb_placement.c
    ${core}/pcb_nav.c ${core}/pcb_view.c ${core}/pcb_trace.c ${core}/pcb_ui.c)
target_include_directories(cabinet_ui PUBLIC "${core}")
target_link_libraries(cabinet_ui PUBLIC lvgl m ZLIB::ZLIB)
add_executable(cabinet_sim simulator.c)
target_link_libraries(cabinet_sim PRIVATE cabinet_ui)

# Optional display-buffer test for machines without a window system.
add_executable(pcb_ui_test EXCLUDE_FROM_ALL ../../tests/pcb_ui_test.c)
target_link_libraries(pcb_ui_test PRIVATE cabinet_ui)

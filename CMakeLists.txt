cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(hardware_cabinet)

# ESP-IDF's FatFs ships exFAT support with no menuconfig switch. Apply the
# same configuration to FatFs and its consumers because it changes FIL's ABI.
idf_component_get_property(fatfs_lib fatfs COMPONENT_LIB)
target_compile_options(${fatfs_lib} PUBLIC
    "$<$<COMPILE_LANGUAGE:C,CXX>:SHELL:-include \"${CMAKE_CURRENT_LIST_DIR}/main/fatfs_config.h\">")

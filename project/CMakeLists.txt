cmake_minimum_required(VERSION 3.16)

# Tell LVGL to look for lv_conf.h via simple include (found through INCLUDE_DIRS "." in main)
add_compile_definitions(LV_CONF_INCLUDE_SIMPLE=1)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(sinebyCos_calendar)

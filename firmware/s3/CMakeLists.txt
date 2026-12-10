cmake_minimum_required(VERSION 3.16)
set(EXTRA_COMPONENT_DIRS ${CMAKE_CURRENT_LIST_DIR}/../irda)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# NAPT table entries for the PDA's connections (lwIP's default is 512).
idf_build_set_property(COMPILE_DEFINITIONS "IP_NAPT_MAX=128" APPEND)
project(pollen)

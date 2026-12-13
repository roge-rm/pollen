cmake_minimum_required(VERSION 3.16)
set(EXTRA_COMPONENT_DIRS ${CMAKE_CURRENT_LIST_DIR}/../irda)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# NAPT table entries for the PDA's connections (lwIP's default is 512).
idf_build_set_property(COMPILE_DEFINITIONS "IP_NAPT_MAX=128" APPEND)
project(pollen)

# exFAT for flash drives. ESP-IDF's fatfs has no Kconfig option for it, so
# main/ffconf_exfat.h is force-included into fatfs and, through its usage
# requirements, into every component that uses it, so they all see the
# same FatFs structures.
idf_component_get_property(fatfs_lib fatfs COMPONENT_LIB)
target_compile_options(${fatfs_lib} PUBLIC
    "$<$<COMPILE_LANGUAGE:C,CXX>:-include${CMAKE_CURRENT_LIST_DIR}/main/ffconf_exfat.h>")

# Our additions to mbedTLS's config (main/mbedtls_user.h), on mbedTLS's own
# libraries and, through their usage requirements, everything that uses them.
foreach(lib mbedtls mbedcrypto mbedx509)
    target_compile_definitions(${lib} PUBLIC
        "MBEDTLS_USER_CONFIG_FILE=\"${CMAKE_CURRENT_LIST_DIR}/main/mbedtls_user.h\"")
endforeach()

# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# With CONFIG_MBEDTLS_DYNAMIC_BUFFER=y (tools/sdkconfig.many_tls), only the
# kit's net_tls may open TLS sessions. In the pinned ESP-IDF version the
# option is not memory-safe by itself; net_tls guards against that
# (components/net_tls/net_tls_dynamic.c), other code that calls mbedTLS does
# not: Espressif's esp-tls with everything on top of it, enterprise Wi-Fi, or
# an app's own calls.
#
# So a build with the option looks at what it has just linked:
# tools/tls_users.py reads the app's map file, and if anything else opens TLS
# sessions the build stops there and the firmware is deleted. There is no
# switch to skip this. Without the option nothing is added to the build.
#
# The check belongs to every app, also to one that does not use net_tls,
# so it is set up here and not in a component. It is called when the app's
# CMakeLists.txt has been read to its end: only then are the configuration
# and the app's target known.

function(kit_tls_check)
    if(NOT CONFIG_MBEDTLS_DYNAMIC_BUFFER)
        return()
    endif()
    # The option has a second fault, which is corrected in ESP-IDF itself
    # (tools/patches/esp-idf-mbedtls-dynamic-send-buffer.patch). Without the
    # patch there is no build.
    idf_build_get_property(idf_path IDF_PATH)
    set(patched_file "${idf_path}/components/mbedtls/port/dynamic/esp_mbedtls_dynamic_impl.c")
    # Look again whenever that file changes, not only when a CMake file does.
    set_property(DIRECTORY "${CMAKE_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${patched_file}")
    file(STRINGS "${patched_file}" patched REGEX "define TX_IDLE_ALERT_MAX")
    if(NOT patched)
        message(FATAL_ERROR
            "CONFIG_MBEDTLS_DYNAMIC_BUFFER=y, but the ESP-IDF in ${idf_path} does not have the kit's "
            "patch for that option, and without it TLS connections can write past their send buffer. "
            "Run ./setup.sh apply-patch, or switch the option off.")
    endif()
    idf_build_get_property(elf EXECUTABLE)
    if(NOT TARGET "${elf}")
        message(FATAL_ERROR
            "CONFIG_MBEDTLS_DYNAMIC_BUFFER=y, but the check that belongs to it cannot be set up: "
            "the app has no target to attach it to (tools/kit_tls_check.cmake).")
    endif()
    idf_build_get_property(python PYTHON)
    idf_build_get_property(build_dir BUILD_DIR)
    idf_build_get_property(project_bin PROJECT_BIN)
    # A step of the link itself, so that nothing made from the .elf file can
    # come before it. The .elf file exists by then, and there may be a .bin
    # file of an earlier build: the script removes both when it stops the build.
    add_custom_command(TARGET "${elf}" POST_BUILD
        COMMAND ${python} "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/tls_users.py"
                "${build_dir}/${CMAKE_PROJECT_NAME}.map"
                --delete "$<TARGET_FILE:${elf}>" "${build_dir}/${project_bin}"
        VERBATIM)
endfunction()

cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL kit_tls_check)

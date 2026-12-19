# SPDX-FileCopyrightText: 2026 Ahmad Abdullah
# SPDX-License-Identifier: Apache-2.0

# kit_proto(): protobuf messages for an app, turned into C code at build time.
#
# In the CMakeLists.txt of a component (usually main/), after
# idf_component_register():
#
#     idf_component_register(SRCS "main.c" PRIV_REQUIRES nanopb ...)
#     kit_proto("sensor.proto")
#
# Each .proto file is run through nanopb's generator
# (third_party/nanopb/generator/nanopb_generator.py), and the result is
# compiled into the component, which can then #include "sensor.pb.h".
# The generated files are in build/proto/<component>/. A file
# "sensor.options" next to "sensor.proto" is read by the generator: it gives
# the largest size of each string and array, so they become plain C arrays.
#
# The generator runs again when a listed .proto or .options file changes,
# and when an .options file is added or taken away.
# It needs the Python environment .tools/kit_env, which setup.sh makes.
# Apps that do not call kit_proto() never run the generator and need neither
# that environment nor third_party/nanopb.
#
# A message that imports another .proto file: list both files.

function(kit_proto)
    get_filename_component(root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
    set(generator "${root}/third_party/nanopb/generator/nanopb_generator.py")
    set(python "${root}/.tools/kit_env/bin/python")

    if(NOT COMPONENT_LIB)
        message(FATAL_ERROR "kit_proto() belongs after idf_component_register() in a component's CMakeLists.txt")
    endif()
    idf_build_get_property(build_components BUILD_COMPONENTS)
    if(NOT "nanopb" IN_LIST build_components)
        message(FATAL_ERROR "kit_proto(): add nanopb to PRIV_REQUIRES of the component '${COMPONENT_NAME}'")
    endif()
    if(NOT EXISTS "${generator}")
        message(FATAL_ERROR "third_party/nanopb is missing. Run ./setup.sh from ${root} to fetch it.")
    endif()
    if(NOT EXISTS "${python}")
        message(FATAL_ERROR "The Python environment for the protobuf generator (.tools/kit_env) is missing. "
                            "Run ./setup.sh from ${root}.")
    endif()

    # One generator at a time: its first run writes a file of its own that
    # the others read.
    get_property(pools GLOBAL PROPERTY JOB_POOLS)
    if(NOT "kit_proto=1" IN_LIST pools)
        set_property(GLOBAL APPEND PROPERTY JOB_POOLS kit_proto=1)
    endif()

    # Every listed file, with its .options file if there is one: a change to
    # any of them regenerates all, which also covers imports between them.
    # CONFIGURE_DEPENDS makes the build notice an .options file that is
    # added or removed later.
    set(inputs "")
    foreach(proto ${ARGN})
        get_filename_component(proto_path "${proto}" ABSOLUTE)
        if(NOT EXISTS "${proto_path}")
            message(FATAL_ERROR "kit_proto(): ${proto_path} does not exist")
        endif()
        list(APPEND inputs "${proto_path}")
        string(REGEX REPLACE "\\.proto$" ".options" options_path "${proto_path}")
        file(GLOB options_found CONFIGURE_DEPENDS "${options_path}")
        list(APPEND inputs ${options_found})
    endforeach()

    set(out_dir "${CMAKE_BINARY_DIR}/proto/${COMPONENT_NAME}")
    file(MAKE_DIRECTORY "${out_dir}")
    set(outputs "")
    foreach(proto ${ARGN})
        get_filename_component(proto_path "${proto}" ABSOLUTE)
        get_filename_component(proto_dir "${proto_path}" DIRECTORY)
        get_filename_component(proto_file "${proto_path}" NAME)
        string(REGEX REPLACE "\\.proto$" "" stem "${proto_file}")
        # The .options file is named in the command (the generator would find
        # it by itself), so that the command differs with and without it and
        # the files are made again when it appears or goes away.
        set(options_arg "")
        if(EXISTS "${proto_dir}/${stem}.options")
            set(options_arg -f "${proto_dir}/${stem}.options")
        endif()
        add_custom_command(
            OUTPUT "${out_dir}/${stem}.pb.c" "${out_dir}/${stem}.pb.h"
            COMMAND "${python}" "${generator}" -q -D "${out_dir}" ${options_arg} "${proto_file}"
            WORKING_DIRECTORY "${proto_dir}"
            DEPENDS ${inputs}
            JOB_POOL kit_proto
            COMMENT "Protobuf: ${proto_file} -> ${stem}.pb.c, ${stem}.pb.h"
            VERBATIM)
        list(APPEND outputs "${out_dir}/${stem}.pb.c" "${out_dir}/${stem}.pb.h")
        target_sources(${COMPONENT_LIB} PRIVATE "${out_dir}/${stem}.pb.c")
    endforeach()
    target_include_directories(${COMPONENT_LIB} PUBLIC "${out_dir}")

    # "idf.py proto" (./run.sh <app> proto) generates without compiling.
    add_custom_target(kit_proto_${COMPONENT_NAME} DEPENDS ${outputs})
    if(NOT TARGET proto)
        add_custom_target(proto)
    endif()
    add_dependencies(proto kit_proto_${COMPONENT_NAME})
endfunction()

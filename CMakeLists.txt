# A PlayStation Remote Play for Windows, for FlatVR.
cmake_minimum_required(VERSION 3.25)
# The names of the exe, of the archive and of what it says of itself. README.md has them too, and
# tools/pack.py looks that they agree.
set(BRIDGE_NAME "console-connector")
set(BRIDGE_TITLE "Console Connector for PlayStation")
project(bridge VERSION 0.9.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# One exe that needs nothing installed.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
option(BRIDGE_CHECKS "Build the checks too" OFF)

find_package(OpenSSL REQUIRED)
find_package(Opus CONFIG REQUIRED)

# Not ours: keys/README.md.
set(FIXED_KEYS "${CMAKE_CURRENT_SOURCE_DIR}/keys/fixed_keys.txt")
if(NOT EXISTS "${FIXED_KEYS}")
    message(FATAL_ERROR "The fixed keys are not there: ${FIXED_KEYS}")
endif()
file(WRITE "${CMAKE_BINARY_DIR}/fixed_keys.rc.new" "FIXED_KEYS RCDATA \"${FIXED_KEYS}\"\n")
configure_file("${CMAKE_BINARY_DIR}/fixed_keys.rc.new" "${CMAKE_BINARY_DIR}/fixed_keys.rc" COPYONLY)
set_source_files_properties("${CMAKE_BINARY_DIR}/fixed_keys.rc" PROPERTIES OBJECT_DEPENDS "${FIXED_KEYS}")

set(PROTOCOL
    src/bytes.cpp src/control.cpp src/dialect.cpp src/discovery.cpp src/http.cpp src/link_test.cpp src/log.cpp src/net.cpp
    src/pad_out.cpp src/pairing.cpp src/pictures.cpp src/port_cipher.cpp src/repair.cpp src/session.cpp
    src/store.cpp src/stream.cpp src/stream_keys.cpp src/talk.cpp "${CMAKE_BINARY_DIR}/fixed_keys.rc")
set(PADS src/hid.cpp src/pad_in.cpp src/ps_pad.cpp)
set(PROGRAM src/main.cpp src/stream_command.cpp media/audio_out.cpp media/video_out.cpp ${PADS})

# What Windows shows of the exe.
string(REPLACE "." "," VERSION_NUMBERS "${PROJECT_VERSION}")
configure_file(src/version.rc.in "${CMAKE_BINARY_DIR}/version.rc" @ONLY)

function(bridge_program name)
    add_executable(${name} ${ARGN})
    target_include_directories(${name} PRIVATE src media)
    target_compile_definitions(${name} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00
        BRIDGE_NAME="${BRIDGE_NAME}" BRIDGE_VERSION="${PROJECT_VERSION}")
    target_compile_options(${name} PRIVATE /W4 /utf-8 /permissive-)
    target_link_libraries(${name} PRIVATE OpenSSL::Crypto Opus::opus)
endfunction()

bridge_program(${BRIDGE_NAME} ${PROTOCOL} ${PROGRAM} "${CMAKE_BINARY_DIR}/version.rc")
# What goes into the archive, just so.
install(TARGETS ${BRIDGE_NAME} RUNTIME DESTINATION .)
install(FILES README.md DESTINATION .)
install(FILES LICENSE DESTINATION . RENAME LICENSE.txt)
install(FILES licenses/THIRD-PARTY.txt licenses/OpenSSL.txt licenses/Opus.txt DESTINATION licenses)
if(BRIDGE_CHECKS)
    # The same bridge, but unable to reach anything outside this PC.
    bridge_program(bridge-here ${PROTOCOL} ${PROGRAM} tests/made_up_pads.cpp)
    target_compile_definitions(bridge-here PRIVATE BRIDGE_THIS_PC_ONLY)
    bridge_program(bridge-checks ${PROTOCOL} ${PADS} tests/checks.cpp tests/live.cpp tests/pads.cpp tests/watch.cpp)
    target_compile_definitions(bridge-checks PRIVATE BRIDGE_THIS_PC_ONLY)
endif()

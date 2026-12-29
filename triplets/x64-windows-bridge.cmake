# OpenSSL and Opus as this bridge wants them: static, release only, and without the names of the
# folders they were built in. A triplet of its own also keeps them apart from every other project's
# in vcpkg's caches.
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE static)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_BUILD_TYPE release)

# Both put __FILE__ into their messages of errors, which is the full path. /d1trimfile takes its
# beginning away. (No backslash at the end: it would swallow the quote after it.)
if(DEFINED CURRENT_BUILDTREES_DIR AND NOT CURRENT_BUILDTREES_DIR MATCHES " ")
    get_filename_component(BRIDGE_BUILDTREES "${CURRENT_BUILDTREES_DIR}" DIRECTORY)
    string(REPLACE "/" "\\" BRIDGE_BUILDTREES "${BRIDGE_BUILDTREES}")
    set(VCPKG_C_FLAGS "/d1trimfile:${BRIDGE_BUILDTREES}")
    set(VCPKG_CXX_FLAGS "${VCPKG_C_FLAGS}")
endif()

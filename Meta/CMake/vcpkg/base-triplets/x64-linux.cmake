set(VCPKG_CMAKE_SYSTEM_NAME Linux)
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)

include(${CMAKE_CURRENT_LIST_DIR}/base.cmake)

# musl says that wchar_t holds ISO 10646 characters in <stdc-predef.h>, which GCC includes in every file and Clang does
# not, and libedit refuses to build without being told.
if(PORT STREQUAL "libedit" AND EXISTS "/lib/ld-musl-x86_64.so.1")
    string(APPEND VCPKG_C_FLAGS " -include stdc-predef.h")
    string(APPEND VCPKG_CXX_FLAGS " -include stdc-predef.h")
endif()

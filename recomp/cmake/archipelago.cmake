# Copyright (C) 2026 HALBERD contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Archipelago support (src/archipelago/): IXWebSocket (BSD-3-Clause) for the
# server's WebSocket, Mbed TLS (Apache-2.0) for wss:// servers such as
# archipelago.gg and zlib (zlib licence) for compressed frames, all pinned by
# deps.sh and used unmodified. Messages are
# JSON, read with the nlohmann/json (MIT) RT64 already carries
# (src/contrib/json/json.hpp).

set(IXWEBSOCKET_DIR "${HALBERD_DEPS_DIR}/IXWebSocket")
set(MBEDTLS_DIR "${HALBERD_DEPS_DIR}/mbedtls")
set(ZLIB_SRC_DIR "${HALBERD_DEPS_DIR}/zlib")
foreach(dep IN ITEMS "${IXWEBSOCKET_DIR}/CMakeLists.txt" "${MBEDTLS_DIR}/CMakeLists.txt" "${ZLIB_SRC_DIR}/zlib.h")
    if (NOT EXISTS "${dep}")
        message(FATAL_ERROR "halberd-recomp: ${dep} is missing; run recomp/deps.sh")
    endif()
endforeach()

# Mbed TLS: the libraries only.
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
set(GEN_FILES OFF CACHE BOOL "" FORCE)
add_subdirectory("${MBEDTLS_DIR}" ${CMAKE_BINARY_DIR}/mbedtls EXCLUDE_FROM_ALL)

# zlib, built here from its sources (static), for IXWebSocket's
# permessage-deflate: Archipelago servers ask clients to support it.
file(GLOB _halberd_zlib_sources "${ZLIB_SRC_DIR}/*.c")
add_library(halberd_zlib STATIC ${_halberd_zlib_sources})
target_include_directories(halberd_zlib PUBLIC "${ZLIB_SRC_DIR}")
if (MSVC OR HALBERD_CLANG_CL)
    target_compile_definitions(halberd_zlib PRIVATE _CRT_SECURE_NO_DEPRECATE _CRT_NONSTDC_NO_DEPRECATE)
else()
    target_compile_definitions(halberd_zlib PRIVATE HAVE_UNISTD_H)
endif()
set_target_properties(halberd_zlib PROPERTIES POSITION_INDEPENDENT_CODE ON)
# FindZLIB (IXWebSocket's find_package(ZLIB REQUIRED)) takes this target.
add_library(ZLIB::ZLIB ALIAS halberd_zlib)
set(ZLIB_FOUND TRUE)
set(ZLIB_INCLUDE_DIR "${ZLIB_SRC_DIR}" CACHE PATH "" FORCE)
set(ZLIB_LIBRARY halberd_zlib CACHE STRING "" FORCE)
set(ZLIB_ROOT "${ZLIB_SRC_DIR}")

# IXWebSocket with Mbed TLS on every system (the same TLS code everywhere).
set(USE_TLS ON CACHE BOOL "" FORCE)
set(USE_MBED_TLS ON CACHE BOOL "" FORCE)
set(USE_OPEN_SSL OFF CACHE BOOL "" FORCE)
set(USE_ZLIB ON CACHE BOOL "" FORCE)
set(IXWEBSOCKET_INSTALL OFF CACHE BOOL "" FORCE)
# FindMbedTLS would look for an installed copy; hand it the one built here.
set(MBEDTLS_FOUND TRUE)
set(MBEDTLS_INCLUDE_DIRS "${MBEDTLS_DIR}/include")
set(MBEDTLS_LIBRARIES mbedtls mbedx509 mbedcrypto)
set(_halberd_shared ${BUILD_SHARED_LIBS})
set(BUILD_SHARED_LIBS OFF)
add_subdirectory("${IXWEBSOCKET_DIR}" ${CMAKE_BINARY_DIR}/IXWebSocket EXCLUDE_FROM_ALL)
set(BUILD_SHARED_LIBS ${_halberd_shared})
target_compile_definitions(ixwebsocket PRIVATE IXWEBSOCKET_USE_MBED_TLS_MIN_VERSION_3)

add_library(halberd_archipelago_deps INTERFACE)
target_include_directories(halberd_archipelago_deps SYSTEM INTERFACE
    "${IXWEBSOCKET_DIR}")
target_link_libraries(halberd_archipelago_deps INTERFACE ixwebsocket mbedtls mbedx509 mbedcrypto halberd_zlib)

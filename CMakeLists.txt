# ===========================================================================
#  mx5rw — Mazda NC (Denso SH7058) read/write core + unified CLI
# ===========================================================================
cmake_minimum_required(VERSION 3.20)

# CMAKE_SOURCE_DIR/CMAKE_CURRENT_SOURCE_DIR are valid before project(), so
# top-level-ness can be checked here — needed below, before project() runs.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(MX5RW_TOP_LEVEL TRUE)
else()
    set(MX5RW_TOP_LEVEL FALSE)
endif()

# The J2534 vendor DLL is 32-bit only, so our bundled platform (below) only
# works from a 32-bit process. A bare `cmake -B build` on Windows defaults to
# the Visual Studio x64 generator, which would silently build the library only
# — not "Windows default". When we're top-level (standalone; a host project's
# own project() call has already fixed the generator/platform by the time we
# get here) and nothing chose an architecture yet, default a Visual Studio
# generator to Win32. Must happen before project(); harmless for generators
# that ignore CMAKE_GENERATOR_PLATFORM (Ninja, Makefiles) since it's only set
# when CMAKE_GENERATOR is already a VS one.
if(MX5RW_TOP_LEVEL AND CMAKE_HOST_WIN32 AND NOT CMAKE_GENERATOR_PLATFORM
   AND CMAKE_GENERATOR MATCHES "Visual Studio")
    # CACHE, not a plain set(): `cmake --build` (no -A at generate time) reads
    # the CMAKE_GENERATOR_PLATFORM cache entry to pick which platform to hand
    # MSBuild. A plain set() steers generation (right toolset, Win32-only .sln)
    # but leaves that cache entry empty, so `cmake --build` still guesses the
    # host's native x64 and fails ("doesn't contain ... Release|x64").
    set(CMAKE_GENERATOR_PLATFORM Win32 CACHE STRING "" FORCE)
endif()

project(mx5rw LANGUAGES CXX)

set(MX5RW_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")

# PROJECT_IS_TOP_LEVEL exists from CMake 3.21; derive it for older CMake.
if(NOT DEFINED PROJECT_IS_TOP_LEVEL)
    set(PROJECT_IS_TOP_LEVEL ${MX5RW_TOP_LEVEL})
endif()

# --- Dependencies the host may already provide -----------------------------
# cansdk: the only hard dependency of the library.
if(NOT TARGET cansdk)
    add_subdirectory("${MX5RW_ROOT}/third_party/cansdk" cansdk)
endif()
# Python: bakes the loader blob into the library.
if(NOT Python3_EXECUTABLE)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
endif()

# --- Embed the clean-room loader (assets/nc_sbl.bin) -----------------------
set(MX5_SBL_BIN "${MX5RW_ROOT}/assets/nc_sbl.bin")
set(MX5_SBL_GEN "${CMAKE_CURRENT_BINARY_DIR}/mx5_sbl_gen.cpp")
add_custom_command(
    OUTPUT "${MX5_SBL_GEN}"
    COMMAND ${Python3_EXECUTABLE} "${MX5RW_ROOT}/tools/embed_binary.py"
            "${MX5_SBL_GEN}" mx5_sbl "${MX5_SBL_BIN}"
    DEPENDS "${MX5RW_ROOT}/tools/embed_binary.py" "${MX5_SBL_BIN}"
    COMMENT "Embedding the NC read/write-SBL blob"
    VERBATIM
)

# --- mx5rw library ---------------------------------------------------------
add_library(mx5rw STATIC
    src/mx5/mx5_security.cpp
    src/mx5/mx5_rom.cpp
    src/mx5/mx5_flash.cpp
    src/mx5/mx5_plan.cpp
    src/mx5/mx5_write.cpp
    src/mx5/mx5_storage.cpp
    src/mx5/mx5_model.cpp
    src/mx5/mx5_readfast.cpp
    src/mx5rw/session.cpp          # the ECU connection (read/write/probe/erase)
    src/mx5rw/capturing_channel.cpp
    "${MX5_SBL_GEN}"
)
add_library(mx5::rw ALIAS mx5rw)
# src/ carries the mx5/, mx5rw/ and core/ (vendored paths.h) prefixes.
target_include_directories(mx5rw PUBLIC "${MX5RW_ROOT}/src")
target_link_libraries(mx5rw PUBLIC cansdk)
target_compile_features(mx5rw PUBLIC cxx_std_20)

# CANmatik's portability guard, when this is built inside it. No-op standalone.
if(COMMAND canmatik_assert_portable)
    canmatik_assert_portable(mx5rw
        src/mx5/mx5_security.h src/mx5/mx5_security.cpp
        src/mx5/mx5_rom.h src/mx5/mx5_rom.cpp
        src/mx5/mx5_flash.h src/mx5/mx5_flash.cpp
        src/mx5/mx5_plan.h src/mx5/mx5_plan.cpp
        src/mx5/mx5_write.h src/mx5/mx5_write.cpp
        src/mx5/mx5_storage.h src/mx5/mx5_storage.cpp
        src/mx5/mx5_model.h src/mx5/mx5_model.cpp
        src/mx5/mx5_readfast.h src/mx5/mx5_readfast.cpp
        src/mx5rw/progress.h
        src/mx5rw/session.h src/mx5rw/session.cpp
        src/mx5rw/capturing_channel.h src/mx5rw/capturing_channel.cpp
    )
endif()

# --- J2534 platform provider -----------------------------------------------
# The CLI needs a J2534 transport. Order of preference:
#   1. A host-provided target (CANmatik's canmatik_platform), auto-detected.
#   2. -DMX5RW_PLATFORM_TARGET=<lib> supplied by whoever builds this.
#   3. Windows default: the bundled direct J2534 platform under platform/win32
#      (cansdk + Win32 only; logging stubbed via platform/compat). It is the
#      32-bit direct path — no 64-bit bridge/surrogate — so a 64-bit CLI still
#      needs an external MX5RW_PLATFORM_TARGET.
if(NOT DEFINED MX5RW_PLATFORM_TARGET AND TARGET canmatik_platform)
    set(MX5RW_PLATFORM_TARGET canmatik_platform)
endif()
if(NOT MX5RW_PLATFORM_TARGET AND WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    add_library(mx5rw_platform STATIC
        platform/win32/j2534_dll_loader.cpp
        platform/win32/registry_scanner.cpp
        platform/win32/j2534_provider.cpp
        platform/win32/j2534_channel.cpp
    )
    # PUBLIC: the repo root, so the CLI's "platform/win32/*.h" includes resolve,
    # and platform/compat/ (the tinylog-free "core/*.h" / "transport/*.h" shims
    # the vendored platform headers and .cpp files include) — the CLI sources
    # need it too, since j2534_provider.h etc. re-expose "transport/*.h".
    target_include_directories(mx5rw_platform PUBLIC
        "${MX5RW_ROOT}"
        "${MX5RW_ROOT}/platform/compat")
    target_link_libraries(mx5rw_platform PUBLIC cansdk)
    target_compile_features(mx5rw_platform PUBLIC cxx_std_20)
    set(MX5RW_PLATFORM_TARGET mx5rw_platform)
    message(STATUS "mx5rw: using the bundled 32-bit J2534 platform (Windows default)")
elseif(NOT MX5RW_PLATFORM_TARGET AND WIN32)
    message(STATUS "mx5rw: the bundled J2534 platform is 32-bit only; "
                   "for a 64-bit CLI set MX5RW_PLATFORM_TARGET")
endif()

if(MX5RW_PLATFORM_TARGET AND TARGET ${MX5RW_PLATFORM_TARGET})
    # Target name mx5rw_cli to avoid colliding with the mx5rw library; the binary
    # is mx5rw(.exe) via OUTPUT_NAME.
    add_executable(mx5rw_cli
        src/mx5rw/main.cpp
        src/mx5rw/keycmd.cpp
        src/mx5rw/write_cli.cpp   # cmd_write
        src/mx5rw/read_cli.cpp  # cmd_read
    )
    set_target_properties(mx5rw_cli PROPERTIES OUTPUT_NAME mx5rw)
    target_compile_features(mx5rw_cli PRIVATE cxx_std_20)
    # attack.cpp's #pragma omp is a harmless no-op without -fopenmp; silence the
    # unknown-pragma warning on the compilers where that's a warning at all.
    target_compile_options(mx5rw_cli PRIVATE
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wno-unknown-pragmas>)
    # The platform target PUBLIC-exports the host include root, so the CLI's
    # platform/win32/*.h includes resolve through the link.
    target_link_libraries(mx5rw_cli PRIVATE mx5rw ${MX5RW_PLATFORM_TARGET})
else()
    message(STATUS "mx5rw: no J2534 platform target (set MX5RW_PLATFORM_TARGET) — "
                   "building the library only, not the CLI")
endif()

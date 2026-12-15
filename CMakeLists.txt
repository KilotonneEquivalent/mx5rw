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

# Ship single-file executables: no MSVC runtime redistributable to install.
# Only when we are top-level — a host project picks its own runtime.
if(MX5RW_TOP_LEVEL AND MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# Both executables are mx5rw's own front ends. A host project embedding this as
# a library wants the library, not our GUI - and its own Dear ImGui target would
# collide with ours - so default them off unless we are the top-level project.
option(MX5RW_BUILD_GUI "Build the mx5rw GUI (Windows, Dear ImGui + Direct3D 11)" ${MX5RW_TOP_LEVEL})
# The CLI is opt-in even when we are top-level: the GUI is the tool people use,
# and the terminal one is for bench work and scripting.
option(MX5RW_BUILD_CLI "Build the optional mx5rw_cli terminal tool" OFF)

if(WIN32)
    enable_language(RC)
endif()

# PROJECT_IS_TOP_LEVEL exists from CMake 3.21; derive it for older CMake.
if(NOT DEFINED PROJECT_IS_TOP_LEVEL)
    set(PROJECT_IS_TOP_LEVEL ${MX5RW_TOP_LEVEL})
endif()

if(PROJECT_IS_TOP_LEVEL)
    include(CTest)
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
    COMMENT "Embedding the NC write-SBL blob"
    VERBATIM
)

# --- mx5rw library ---------------------------------------------------------
add_library(mx5rw STATIC
    src/mx5/mx5_security.cpp
    src/mx5/mx5_rom.cpp
    src/mx5/mx5_flash.cpp
    src/mx5/mx5_plan.cpp
    src/mx5/mx5_write.cpp
    src/mx5/mx5_postmortem.cpp
    src/mx5/mx5_storage.cpp
    src/mx5/mx5_model.cpp
    src/mx5/mx5_readfast.cpp
    src/mx5/mx5_verify.cpp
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
        src/mx5/mx5_postmortem.h src/mx5/mx5_postmortem.cpp
        src/mx5/mx5_storage.h src/mx5/mx5_storage.cpp
        src/mx5/mx5_model.h src/mx5/mx5_model.cpp
        src/mx5/mx5_readfast.h src/mx5/mx5_readfast.cpp
        src/mx5/mx5_verify.h src/mx5/mx5_verify.cpp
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
    if(MX5RW_BUILD_CLI)
    # --- TinyLog: the CLI's session log (mx5rw_cli-<stamp>.log) --------------
    # CLI only — the mx5rw library stays tinylog-free (portable). Under CANmatik
    # the `tinylog` target already exists; standalone, build it the same way
    # CANmatik does: log.cc as a static library over the submodule's own zstd,
    # bypassing TinyLog's CMakeLists (it sets global -Ofast/CXX_FLAGS).
    if(NOT TARGET tinylog)
        set(MX5RW_TINYLOG "${MX5RW_ROOT}/third_party/tinylog")
        if(NOT EXISTS "${MX5RW_TINYLOG}/log.cc")
            message(FATAL_ERROR "third_party/tinylog is empty — run: git submodule update --init --recursive")
        endif()
        if(NOT TARGET libzstd_static)
            set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
            set(ZSTD_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
            set(ZSTD_BUILD_SHARED   OFF CACHE BOOL "" FORCE)
            set(ZSTD_BUILD_STATIC   ON  CACHE BOOL "" FORCE)
            add_subdirectory("${MX5RW_TINYLOG}/vendor/zstd/build/cmake" zstd)
        endif()
        add_library(tinylog STATIC "${MX5RW_TINYLOG}/log.cc")
        target_include_directories(tinylog PUBLIC "${MX5RW_TINYLOG}")
        target_include_directories(tinylog PRIVATE "${MX5RW_TINYLOG}/vendor/zstd/lib")
        target_link_libraries(tinylog PRIVATE libzstd_static)
        target_compile_features(tinylog PUBLIC cxx_std_20)
        target_compile_options(tinylog PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/w,-w>)
    endif()

    # The optional terminal tool, shipped as mx5rw_cli.exe.
    add_executable(mx5rw_cli
        src/mx5rw/main.cpp
        src/mx5rw/cli_log.cpp     # say(): console + TinyLog session log
        src/mx5rw/keycmd.cpp
        src/mx5rw/write_cli.cpp   # cmd_write
        src/mx5rw/read_cli.cpp  # cmd_read
        "${MX5RW_ROOT}/assets/mx5rw.rc"
    )
    target_compile_features(mx5rw_cli PRIVATE cxx_std_20)
    target_compile_options(mx5rw_cli PRIVATE
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wno-unknown-pragmas>)
    # The platform target PUBLIC-exports the host include root, so the CLI's
    # platform/win32/*.h includes resolve through the link.
    target_link_libraries(mx5rw_cli PRIVATE mx5rw ${MX5RW_PLATFORM_TARGET} tinylog)
    endif()

    # --- GUI (Dear ImGui, Win32 + Direct3D 11) -------------------------------
    if(MX5RW_BUILD_GUI AND WIN32)
        include(FetchContent)
        FetchContent_Declare(imgui
            GIT_REPOSITORY https://github.com/ocornut/imgui.git
            GIT_TAG        v1.91.5
            GIT_SHALLOW    TRUE)
        FetchContent_MakeAvailable(imgui)

        # ImGui ships sources, not a CMake target: compile the core plus the two
        # backends we use into one static library. Skipped if the host already
        # defines `imgui` - two targets of one name is a hard CMake error.
        if(NOT TARGET imgui)
        add_library(imgui STATIC
            "${imgui_SOURCE_DIR}/imgui.cpp"
            "${imgui_SOURCE_DIR}/imgui_draw.cpp"
            "${imgui_SOURCE_DIR}/imgui_tables.cpp"
            "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
            "${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp"
            "${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp"
        )
        target_include_directories(imgui PUBLIC
            "${imgui_SOURCE_DIR}" "${imgui_SOURCE_DIR}/backends")
        target_link_libraries(imgui PUBLIC d3d11 dxgi d3dcompiler)
        target_compile_features(imgui PUBLIC cxx_std_20)
        target_compile_options(imgui PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/w>)
        endif()

        # Translations: every lang/*.lang becomes one language inside the binary,
        # so a new language means dropping a file in lang/ and rebuilding.
        file(GLOB MX5RW_LANG_FILES CONFIGURE_DEPENDS "${MX5RW_ROOT}/lang/*.lang")
        set(MX5_LANG_GEN "${CMAKE_CURRENT_BINARY_DIR}/mx5_lang_gen.cpp")
        add_custom_command(
            OUTPUT "${MX5_LANG_GEN}"
            COMMAND ${Python3_EXECUTABLE} "${MX5RW_ROOT}/tools/embed_lang.py"
                    "${MX5_LANG_GEN}" ${MX5RW_LANG_FILES}
            DEPENDS "${MX5RW_ROOT}/tools/embed_lang.py" ${MX5RW_LANG_FILES}
            COMMENT "Baking the UI translations"
            VERBATIM
        )

        # The licence the first-run screen shows.
        set(MX5_LICENSE_GEN "${CMAKE_CURRENT_BINARY_DIR}/mx5_license_gen.cpp")
        add_custom_command(
            OUTPUT "${MX5_LICENSE_GEN}"
            COMMAND ${Python3_EXECUTABLE} "${MX5RW_ROOT}/tools/embed_binary.py"
                    "${MX5_LICENSE_GEN}" mx5_license "${MX5RW_ROOT}/LICENSE"
            DEPENDS "${MX5RW_ROOT}/tools/embed_binary.py" "${MX5RW_ROOT}/LICENSE"
            COMMENT "Embedding the licence"
            VERBATIM
        )

        add_executable(mx5rw_gui WIN32
            src/gui/main.cpp
            src/gui/app.cpp
            src/gui/gui_log.cpp
            src/gui/i18n.cpp
            "${MX5_LANG_GEN}"
            "${MX5_LICENSE_GEN}"
            "${MX5RW_ROOT}/assets/mx5rw.rc"
        )
        # The default, user-facing binary: mx5rw.exe IS the GUI.
        set_target_properties(mx5rw_gui PROPERTIES OUTPUT_NAME mx5rw)
        target_compile_features(mx5rw_gui PRIVATE cxx_std_20)
        target_link_libraries(mx5rw_gui PRIVATE mx5rw ${MX5RW_PLATFORM_TARGET} imgui comdlg32)
    endif()
else()
    message(STATUS "mx5rw: no J2534 platform target (set MX5RW_PLATFORM_TARGET) — "
                   "building the library only, not the CLI")
endif()

# --- Regression tests ------------------------------------------------------
if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)
    add_executable(mx5rw_erase_regression_test
        tests/test_mx5_erase.cpp
        firmware/nc_sbl/flash_map.c
    )
    # The production cross-build compiles flash_map.c as C. This host-only test
    # keeps the standalone project C++-only while exercising the identical file.
    set_source_files_properties(firmware/nc_sbl/flash_map.c PROPERTIES LANGUAGE CXX)
    target_include_directories(mx5rw_erase_regression_test PRIVATE
        "${MX5RW_ROOT}/firmware/nc_sbl")
    target_link_libraries(mx5rw_erase_regression_test PRIVATE mx5rw)
    target_compile_features(mx5rw_erase_regression_test PRIVATE cxx_std_20)
    add_test(NAME mx5rw_erase_regression COMMAND mx5rw_erase_regression_test)

    if(TARGET mx5rw_cli)
        add_test(NAME mx5rw_cli_embedded_sbl_only
            COMMAND ${CMAKE_COMMAND}
                -DCLI=$<TARGET_FILE:mx5rw_cli>
                -P "${MX5RW_ROOT}/tests/check_cli_no_sbl.cmake")
    endif()
endif()

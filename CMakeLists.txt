cmake_minimum_required(VERSION 3.22)
project(p5psp VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(P5PSP_BUILD_TESTS "Build clean-room unit and integration tests" ON)
option(P5PSP_TARGET_PS5 "Build for PlayStation 5 (Prospero) target" OFF)

add_library(p5psp_core STATIC
    src/core/cheats/cwcheat.cpp
    src/core/config/game_config.cpp
    src/core/state/save_state.cpp
    src/core/net/adhoc_hub.cpp
    src/core/memory/psp_memory.cpp
    src/core/cpu/allegrex.cpp
    src/core/cpu/vfpu.cpp
    src/core/crypto/kirk_engine.cpp
    src/core/loader/deflate.cpp
    src/core/loader/png_decoder.cpp
    src/core/loader/png_encoder.cpp
    src/core/loader/prx_decryptor.cpp
    src/core/loader/pbp_loader.cpp
    src/core/loader/elf_loader.cpp
    src/core/loader/iso_loader.cpp
    src/core/loader/disc_cache.cpp
    src/core/gpu/psp_ge.cpp
    src/core/audio/psp_atrac3plus.cpp
    src/core/audio/psp_sas.cpp
    src/core/hle/psp_hle.cpp
    src/ui/ui_canvas.cpp
    src/ui/ui_font.cpp
    src/ui/ui_sfx.cpp
    src/ui/ui_shell.cpp
    src/ui/ui_control_center.cpp
)

target_include_directories(p5psp_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_options(p5psp_core PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Werror
)

if(P5PSP_TARGET_PS5)
    target_compile_definitions(p5psp_core PUBLIC P5PSP_PLATFORM_PS5=1)
    # PS5 homebrew links cleanly with -fno-exceptions -fno-rtti across platform runtime boundaries.
    target_compile_options(p5psp_core PRIVATE -O3 -march=znver2 -fno-exceptions -fno-rtti)
else()
    target_compile_definitions(p5psp_core PUBLIC P5PSP_PLATFORM_HOST=1)
endif()

add_library(p5psp_platform STATIC
    src/platform/pal.cpp
    src/platform/ps5/ps5_rdna2_gpu.cpp
)

target_include_directories(p5psp_platform
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(p5psp_platform
    PUBLIC
        p5psp_core
)

target_compile_options(p5psp_platform PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Werror
)

if(P5PSP_TARGET_PS5)
    target_compile_options(p5psp_platform PRIVATE -O3 -march=znver2 -fno-exceptions -fno-rtti)
    target_link_libraries(p5psp_platform PUBLIC ScePad SceUserService SceAudioOut)
endif()

add_executable(p5psp_cli
    src/app/main.cpp
)

target_link_libraries(p5psp_cli
    PRIVATE
        p5psp_platform
        p5psp_core
)

target_compile_options(p5psp_cli PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Werror
)

if(P5PSP_BUILD_TESTS AND NOT P5PSP_TARGET_PS5)
    enable_testing()

    add_executable(p5psp_tests
        tests/test_main.cpp
        tests/test_memory.cpp
        tests/test_allegrex.cpp
        tests/test_vfpu.cpp
        tests/test_loaders.cpp
        tests/test_hle.cpp
        tests/test_ui.cpp
    )

    target_link_libraries(p5psp_tests
        PRIVATE
            p5psp_platform
            p5psp_core
    )

    target_compile_definitions(p5psp_tests PRIVATE
        P5PSP_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    )

    target_compile_options(p5psp_tests PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Werror
    )

    add_test(NAME p5psp_unit_tests COMMAND p5psp_tests)
    add_test(
        NAME p5psp_ps5_param_validation
        COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/ps5/tools/validate_param.py
                ${CMAKE_CURRENT_SOURCE_DIR}/ps5/sce_sys/param.json
    )
endif()

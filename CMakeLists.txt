cmake_minimum_required(VERSION 3.20)
project(tst_miner VERSION 2.3.0 LANGUAGES C CXX)
if(MSVC)
    add_compile_options(/utf-8)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/experimental:deterministic>)
    add_link_options(/Brepro)
endif()
# Keep executables in the binary dir root regardless of VS multi-config subdirectory.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
foreach(_cfg Release Debug RelWithDebInfo MinSizeRel)
    string(TOUPPER "${_cfg}" _CFG)
    set("CMAKE_RUNTIME_OUTPUT_DIRECTORY_${_CFG}" "${CMAKE_BINARY_DIR}")
endforeach()

add_library(tst_blake2 STATIC third_party/swap-c29/blake2b-ref.c)
target_include_directories(tst_blake2 PUBLIC third_party/swap-c29)
set_target_properties(tst_blake2 PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)

add_library(tst_consensus STATIC src/consensus/coin.cpp src/consensus/cuckaroo29s.cpp src/consensus/text.cpp)
target_compile_features(tst_consensus PUBLIC cxx_std_20)
set_target_properties(tst_consensus PROPERTIES CXX_EXTENSIONS NO)
target_include_directories(tst_consensus PUBLIC include)
target_link_libraries(tst_consensus PRIVATE tst_blake2)
if(MSVC)
    target_compile_options(tst_consensus PRIVATE /W4 /permissive-)
else()
    target_compile_options(tst_consensus PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
endif()

add_executable(tst-verify src/cli/verify.cpp)
target_link_libraries(tst-verify PRIVATE tst_consensus)

add_library(tst_autotune STATIC src/autotune/autotune.cpp src/autotune/profile_store.cpp)
set_target_properties(tst_autotune PROPERTIES CXX_EXTENSIONS NO)
target_link_libraries(tst_autotune PUBLIC tst_consensus)
if(MSVC)
    target_compile_options(tst_autotune PRIVATE /W4 /permissive-)
else()
    target_compile_options(tst_autotune PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
endif()

add_library(tst_solver STATIC src/solver/cpu_reference.cpp)
target_compile_features(tst_solver PUBLIC cxx_std_20)
set_target_properties(tst_solver PROPERTIES CXX_EXTENSIONS NO)
target_link_libraries(tst_solver PUBLIC tst_consensus)
if(MSVC)
    target_compile_options(tst_solver PRIVATE /W4 /permissive-)
else()
    target_compile_options(tst_solver PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
endif()
add_executable(tst-solve src/cli/solve.cpp)
target_link_libraries(tst-solve PRIVATE tst_solver)

add_library(tst_constellation STATIC src/constellation/supervisor.cpp)
target_compile_features(tst_constellation PUBLIC cxx_std_20)
set_target_properties(tst_constellation PROPERTIES CXX_EXTENSIONS NO)
target_include_directories(tst_constellation PUBLIC include)
if(MSVC)
    target_compile_options(tst_constellation PRIVATE /W4 /permissive-)
else()
    target_compile_options(tst_constellation PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
endif()

add_library(tst_constellation_c2 STATIC
    src/constellation/c2_ipc.cpp
    src/constellation/c2_process.cpp
    src/constellation/c2_runtime.cpp)
target_compile_features(tst_constellation_c2 PUBLIC cxx_std_20)
set_target_properties(tst_constellation_c2 PROPERTIES CXX_EXTENSIONS NO)
target_link_libraries(tst_constellation_c2 PUBLIC tst_constellation tst_consensus tst_cuda PRIVATE tst_yyjson)
if(MSVC)
    target_compile_options(tst_constellation_c2 PRIVATE /W4 /permissive-)
else()
    target_compile_options(tst_constellation_c2 PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
endif()

add_library(tst_yyjson STATIC third_party/yyjson/yyjson.c)
target_include_directories(tst_yyjson PUBLIC third_party/yyjson)
target_compile_definitions(tst_yyjson PUBLIC YYJSON_DISABLE_UTILS=1
    YYJSON_DISABLE_NON_STANDARD=1 YYJSON_DISABLE_FAST_FP_CONV=1)
set_target_properties(tst_yyjson PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
find_package(Threads REQUIRED)
add_library(tst_stratum STATIC src/stratum/protocol.cpp src/stratum/coin_plugin.cpp src/stratum/swap_pool_dialect.cpp
    src/stratum/client.cpp src/stratum/supervisor.cpp)
target_compile_features(tst_stratum PUBLIC cxx_std_20)
set_target_properties(tst_stratum PROPERTIES CXX_EXTENSIONS NO)
target_link_libraries(tst_stratum PUBLIC tst_solver PRIVATE tst_yyjson Threads::Threads)
if(WIN32)
    target_link_libraries(tst_stratum PRIVATE ws2_32)
endif()
if(MSVC)
    target_compile_options(tst_stratum PRIVATE /W4 /permissive-)
else()
    target_compile_options(tst_stratum PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
endif()
add_library(tst_config STATIC src/config/config.cpp)
target_compile_features(tst_config PUBLIC cxx_std_20)
set_target_properties(tst_config PROPERTIES CXX_EXTENSIONS NO)
target_link_libraries(tst_config PUBLIC tst_stratum tst_yyjson)
if(MSVC)
    target_compile_options(tst_config PRIVATE /W4 /permissive-)
else()
    target_compile_options(tst_config PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
endif()

if(DEFINED TST_BUILD_IDENTITY AND NOT TST_BUILD_IDENTITY STREQUAL "")
    set(TST_GIT_SHORT "${TST_BUILD_IDENTITY}")
else()
    execute_process(COMMAND git rev-parse --short HEAD
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE TST_GIT_SHORT OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE TST_GIT_STATUS ERROR_QUIET)
    if(NOT TST_GIT_STATUS EQUAL 0 OR TST_GIT_SHORT STREQUAL "")
        set(TST_GIT_SHORT "source")
    endif()
endif()
set(TST_CLI_SOURCES
    src/cli/session.cpp src/cli/pool_display.cpp src/cli/console_panels.cpp
    src/cli/keyboard.cpp src/cli/stats_store.cpp src/cli/pool_telemetry.cpp
    src/cli/aurel_thermal.cpp src/cli/aurel_installer.cpp
    src/cli/energy_accounting.cpp src/cli/guardian.cpp src/cli/observatory.cpp src/cli/monitor_api.cpp
    src/cli/dashboard_assets.cpp src/cli/node_monitor.cpp src/cli/coordinator.cpp
    src/cli/setup_wizard.cpp src/cli/diagnostics.cpp src/cli/hardware.cpp
    src/cli/sha256.cpp src/cli/constellation_session.cpp
    src/constellation/constellation_worker.cpp)
add_executable(tst-session ${TST_CLI_SOURCES})
target_compile_definitions(tst-session PRIVATE TST_BUILD_IDENTITY="${TST_GIT_SHORT}")
target_link_libraries(tst-session PRIVATE tst_config tst_stratum tst_yyjson tst_constellation_c2 ${CMAKE_DL_LIBS})
# CPU-only combined CLI used by the release launcher for help/configuration
# commands. It never links the CUDA driver.
add_executable(tst-cli ${TST_CLI_SOURCES})
target_compile_definitions(tst-cli PRIVATE TST_MINER_CLI=1 TST_BUILD_IDENTITY="${TST_GIT_SHORT}")
target_link_libraries(tst-cli PRIVATE tst_config tst_stratum tst_cuda tst_yyjson tst_constellation_c2 ${CMAKE_DL_LIBS})

# CUDA remains optional. Kernels compile to embedded PTX; host uses only Driver API.
# OFF leaves the complete CPU build and fake-driver tests independent of CUDA.
option(TST_ENABLE_CUDA "Build NVIDIA CUDA solver (requires installed toolkit/nvcc)" OFF)
add_library(tst_cuda STATIC src/cuda/backend.cpp src/cuda/native.cpp src/cuda/solver.cpp)
target_compile_features(tst_cuda PUBLIC cxx_std_20)
set_target_properties(tst_cuda PROPERTIES CXX_EXTENSIONS NO)
target_link_libraries(tst_cuda PUBLIC tst_solver ${CMAKE_DL_LIBS})
target_link_libraries(tst-session PRIVATE tst_cuda)
if(TST_ENABLE_CUDA)
    target_compile_definitions(tst-session PRIVATE TST_SESSION_CUDA=1)
    find_package(CUDAToolkit REQUIRED)
    if(NOT CUDAToolkit_NVCC_EXECUTABLE)
        message(FATAL_ERROR "TST_ENABLE_CUDA requires an existing nvcc compiler")
    endif()
    set(TST_CUDA_ARCHITECTURE "86" CACHE STRING "PTX compute target; 86 initially targets RTX 3080")
    if(NOT TST_CUDA_ARCHITECTURE MATCHES "^[0-9]+$")
        message(FATAL_ERROR "TST_CUDA_ARCHITECTURE must be a single numeric compute target")
    endif()
    set(ptx_dir "${CMAKE_CURRENT_BINARY_DIR}/cuda-generated/compute_${TST_CUDA_ARCHITECTURE}")
    file(MAKE_DIRECTORY "${ptx_dir}")
    add_custom_command(OUTPUT "${ptx_dir}/tst_cuda_ptx.hpp"
        COMMAND "${CUDAToolkit_NVCC_EXECUTABLE}" --ptx --std=c++17
            "--gpu-architecture=compute_${TST_CUDA_ARCHITECTURE}"
            "-I${CMAKE_CURRENT_SOURCE_DIR}/include"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/cuda/kernels.cu" -o "${ptx_dir}/tst_cuda.ptx"
        COMMAND "${CMAKE_COMMAND}" "-DINPUT=${ptx_dir}/tst_cuda.ptx"
            "-DOUTPUT=${ptx_dir}/tst_cuda_ptx.hpp" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedPtx.cmake"
        DEPENDS src/cuda/kernels.cu src/cuda/v2_kernels.cuh include/tst/detail/cuda_algorithm.hpp cmake/EmbedPtx.cmake
        BYPRODUCTS "${ptx_dir}/tst_cuda.ptx" VERBATIM)
    target_sources(tst_cuda PRIVATE src/cuda/executor.cpp src/cuda/v2_executor.cpp "${ptx_dir}/tst_cuda_ptx.hpp")
    target_include_directories(tst_cuda PRIVATE "${ptx_dir}")
    target_compile_definitions(tst_cuda PRIVATE TST_CUDA_PTX_ARCH=${TST_CUDA_ARCHITECTURE})
    target_link_libraries(tst_cuda PRIVATE CUDA::cuda_driver)
    target_compile_definitions(tst_cuda PRIVATE TST_HAS_CUDA=1)
endif()
if(MSVC)
    target_compile_options(tst_cuda PRIVATE /W4 /permissive-)
else()
    target_compile_options(tst_cuda PRIVATE -Wall -Wextra -Wpedantic -Wconversion)
endif()
add_executable(tst-cuda-solve src/cli/cuda_solve.cpp)
target_link_libraries(tst-cuda-solve PRIVATE tst_cuda Threads::Threads)
add_executable(tst-cuda-info src/cli/cuda_info.cpp)
target_link_libraries(tst-cuda-info PRIVATE tst_cuda)

include(CTest)
if(BUILD_TESTING)
    add_executable(tst-autotune-tests tests/autotune_tests.cpp)
    target_link_libraries(tst-autotune-tests PRIVATE tst_autotune Threads::Threads)
    add_test(NAME autotune-host COMMAND tst-autotune-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/phase2b4-synthetic-positive.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt"
        "${CMAKE_CURRENT_BINARY_DIR}")
    set_tests_properties(autotune-host PROPERTIES TIMEOUT 10)

    add_library(swap_oracle STATIC third_party/swap-c29/cuckaroo29s.cpp tests/oracle/oracle.cpp)
    target_compile_features(swap_oracle PRIVATE cxx_std_20)
    target_include_directories(swap_oracle PRIVATE include tests/oracle)
    target_link_libraries(swap_oracle PRIVATE tst_blake2)
    if(MSVC)
        target_include_directories(swap_oracle PRIVATE tests/oracle/msvc)
        target_compile_definitions(swap_oracle PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    endif()
    add_executable(tst-consensus-tests tests/consensus_tests.cpp)
    target_include_directories(tst-consensus-tests PRIVATE tests/oracle src/consensus)
    target_link_libraries(tst-consensus-tests PRIVATE tst_consensus swap_oracle)
    add_test(NAME consensus-differential COMMAND tst-consensus-tests)
    set_tests_properties(consensus-differential PROPERTIES TIMEOUT 30)
    set(swap_mainnet_fixtures)
    foreach(height IN ITEMS 16276122 16276123 16276124)
        list(APPEND swap_mainnet_fixtures "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-${height}.txt")
    endforeach()
    add_test(NAME authoritative-positive-fixtures
        COMMAND tst-consensus-tests --mainnet-fixtures ${swap_mainnet_fixtures})
    set_tests_properties(authoritative-positive-fixtures PROPERTIES TIMEOUT 30)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(NAME independent-arithmetic-and-cli
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_cli.py
        $<TARGET_FILE:tst-verify> $<TARGET_FILE:tst-consensus-tests> ${swap_mainnet_fixtures})
    set_tests_properties(independent-arithmetic-and-cli PROPERTIES TIMEOUT 30)
    # A deliberately reduced verifier, never a mainnet consensus oracle.
    # The admitted official source has a hardcoded EDGEBITS constant: change only
    # that constant in build-directory copies; retain all original notices/code.
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/third_party/swap-c29/cuckaroo29s.cpp" reduced_source)
    if(NOT reduced_source MATCHES "#define EDGEBITS 29")
        message(FATAL_ERROR "Pinned official oracle constant changed")
    endif()
    foreach(bits IN ITEMS 10 12)
        string(REPLACE "#define EDGEBITS 29" "#define EDGEBITS ${bits}" generated "${reduced_source}")
        file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/reduced-oracle")
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/reduced-oracle/cuckaroo${bits}.cpp" "${generated}")
        add_library(swap_reduced_${bits} STATIC
            "${CMAKE_CURRENT_BINARY_DIR}/reduced-oracle/cuckaroo${bits}.cpp" tests/oracle/reduced.cpp)
        target_compile_features(swap_reduced_${bits} PRIVATE cxx_std_20)
        target_compile_definitions(swap_reduced_${bits} PRIVATE
            Cuckaroo29S=SwapReduced${bits} siphash_keys=SwapReducedKeys${bits}
            TST_REDUCED_VERIFY=tst_reduced_verify${bits})
        target_include_directories(swap_reduced_${bits} PRIVATE include)
        target_link_libraries(swap_reduced_${bits} PRIVATE tst_blake2)
        if(MSVC)
            target_include_directories(swap_reduced_${bits} PRIVATE tests/oracle/msvc)
            target_compile_definitions(swap_reduced_${bits} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
    endforeach()
    add_executable(tst-solver-tests tests/solver_tests.cpp)
    target_compile_definitions(tst-solver-tests PRIVATE
        TST_REDUCED_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/reduced-10-v1.txt")
    target_include_directories(tst-solver-tests PRIVATE tests/oracle)
    target_link_libraries(tst-solver-tests PRIVATE tst_solver swap_oracle swap_reduced_10 swap_reduced_12)
    add_test(NAME solver-reference COMMAND tst-solver-tests)
    set_tests_properties(solver-reference PROPERTIES TIMEOUT 30)
    add_test(NAME solver-offline-cli COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_solver_cli.py $<TARGET_FILE:tst-solve>)
    set_tests_properties(solver-offline-cli PROPERTIES TIMEOUT 30)

    add_test(NAME cuda-ptx-embedding COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_cuda_build.py "${CMAKE_COMMAND}"
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedPtx.cmake)
    set_tests_properties(cuda-ptx-embedding PROPERTIES TIMEOUT 10)
    add_executable(tst-cuda-solver-tests tests/cuda_solver_tests.cpp)
    target_compile_definitions(tst-cuda-solver-tests PRIVATE
        TST_SYNTHETIC_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/phase2b4-synthetic-positive.txt")
    add_test(NAME synthetic-positive-regression COMMAND tst-consensus-tests --synthetic-proof
        ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/phase2b4-synthetic-positive.txt)
    set_tests_properties(synthetic-positive-regression PROPERTIES TIMEOUT 30)
    target_include_directories(tst-cuda-solver-tests PRIVATE tests/oracle)
    target_link_libraries(tst-cuda-solver-tests PRIVATE tst_cuda swap_oracle swap_reduced_10 swap_reduced_12 Threads::Threads)
    add_test(NAME cuda-solver-host COMMAND tst-cuda-solver-tests)
    set_tests_properties(cuda-solver-host PROPERTIES TIMEOUT 30)
    add_executable(tst-cuda-tests tests/cuda_tests.cpp)
    target_link_libraries(tst-cuda-tests PRIVATE tst_cuda)
    add_test(NAME cuda-backend-interface COMMAND tst-cuda-tests)
    set_tests_properties(cuda-backend-interface PROPERTIES TIMEOUT 10)
    add_test(NAME cuda-info-help COMMAND tst-cuda-info --help)
    set_tests_properties(cuda-info-help PROPERTIES TIMEOUT 5)
    if(NOT TST_ENABLE_CUDA)
        add_test(NAME cuda-disabled-cli COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_cuda_cli.py $<TARGET_FILE:tst-cuda-info>)
        set_tests_properties(cuda-disabled-cli PROPERTIES TIMEOUT 10)
        add_test(NAME cuda-solver-cli COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_cuda_solver_cli.py $<TARGET_FILE:tst-cuda-solve>)
        set_tests_properties(cuda-solver-cli PROPERTIES TIMEOUT 10)
    endif()

    add_executable(tst-stratum-tests tests/stratum_tests.cpp)
    target_link_libraries(tst-stratum-tests PRIVATE tst_stratum)
    add_test(NAME stratum-protocol COMMAND tst-stratum-tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/micropool-reject.jsonl"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt")
    set_tests_properties(stratum-protocol PROPERTIES TIMEOUT 300)
    add_test(NAME stratum-offline-lifecycle COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_stratum.py $<TARGET_FILE:tst-session> $<TARGET_FILE:tst-stratum-tests>)
    set_tests_properties(stratum-offline-lifecycle PROPERTIES TIMEOUT 90)
    add_executable(tst-constellation-tests tests/constellation_tests.cpp)
    target_link_libraries(tst-constellation-tests PRIVATE tst_constellation)
    add_test(NAME constellation-ownership COMMAND tst-constellation-tests)
    set_tests_properties(constellation-ownership PROPERTIES TIMEOUT 10)

    add_executable(tst-constellation-mock-worker src/constellation/c2_mock_worker.cpp)
    target_link_libraries(tst-constellation-mock-worker PRIVATE tst_constellation_c2)
    add_executable(tst-constellation-c2-tests tests/constellation_c2_tests.cpp
        src/cli/observatory.cpp src/cli/pool_telemetry.cpp src/cli/energy_accounting.cpp src/cli/aurel_thermal.cpp src/cli/aurel_installer.cpp src/cli/sha256.cpp)
    target_include_directories(tst-constellation-c2-tests PRIVATE src/cli)
    target_link_libraries(tst-constellation-c2-tests PRIVATE tst_constellation_c2 tst_stratum tst_yyjson)
    add_test(NAME constellation-c2 COMMAND tst-constellation-c2-tests
        $<TARGET_FILE:tst-constellation-mock-worker>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt)
    set_tests_properties(constellation-c2 PROPERTIES TIMEOUT 90)

    add_executable(tst-pool-display-tests tests/pool_display_standin.cpp src/cli/session.cpp
        src/cli/pool_display.cpp src/cli/console_panels.cpp src/cli/keyboard.cpp src/cli/stats_store.cpp
        src/cli/pool_telemetry.cpp src/cli/energy_accounting.cpp src/cli/guardian.cpp src/cli/observatory.cpp src/cli/monitor_api.cpp
        src/cli/aurel_thermal.cpp src/cli/aurel_installer.cpp
        src/cli/dashboard_assets.cpp src/cli/node_monitor.cpp src/cli/coordinator.cpp
        src/cli/setup_wizard.cpp src/cli/diagnostics.cpp src/cli/hardware.cpp src/cli/sha256.cpp
        src/cli/constellation_session.cpp src/constellation/constellation_worker.cpp)
    target_include_directories(tst-pool-display-tests PRIVATE src/cli)
    target_compile_definitions(tst-pool-display-tests PRIVATE TST_SESSION_SHIP=1
        TST_DISPLAY_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt")
    target_link_libraries(tst-pool-display-tests PRIVATE tst_config tst_cuda tst_stratum tst_yyjson tst_constellation_c2 ${CMAKE_DL_LIBS})
    if(WIN32)
        target_compile_definitions(tst-pool-display-tests PRIVATE
            TST_ALLOW_SYNTHETIC_CUDA_DRIVER=1 TST_ALLOW_SYNTHETIC_NVML=1)
    endif()
    add_executable(tst-pool-display-8g tests/pool_display_standin.cpp src/cli/session.cpp
        src/cli/pool_display.cpp src/cli/console_panels.cpp src/cli/keyboard.cpp src/cli/stats_store.cpp
        src/cli/pool_telemetry.cpp src/cli/energy_accounting.cpp src/cli/guardian.cpp src/cli/observatory.cpp src/cli/monitor_api.cpp
        src/cli/aurel_thermal.cpp src/cli/aurel_installer.cpp
        src/cli/dashboard_assets.cpp src/cli/node_monitor.cpp src/cli/coordinator.cpp
        src/cli/setup_wizard.cpp src/cli/diagnostics.cpp src/cli/hardware.cpp src/cli/sha256.cpp
        src/cli/constellation_session.cpp src/constellation/constellation_worker.cpp)
    target_include_directories(tst-pool-display-8g PRIVATE src/cli)
    target_compile_definitions(tst-pool-display-8g PRIVATE TST_SESSION_SHIP=1 X10_MEM8=1
        TST_DISPLAY_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt")
    target_link_libraries(tst-pool-display-8g PRIVATE tst_config tst_cuda tst_stratum tst_yyjson tst_constellation_c2 ${CMAKE_DL_LIBS})
    add_test(NAME pool-display-cli COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_pool_display.py
        $<TARGET_FILE:tst-pool-display-tests> ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt)
    set_tests_properties(pool-display-cli PROPERTIES TIMEOUT 30)
    add_test(NAME watchdog-recovery-cli COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_recovery_watchdog.py
        $<TARGET_FILE:tst-pool-display-tests> ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt)
    set_tests_properties(watchdog-recovery-cli PROPERTIES TIMEOUT 90)
    add_test(NAME observatory-api COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_observatory.py
        $<TARGET_FILE:tst-pool-display-tests> ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt)
    set_tests_properties(observatory-api PROPERTIES TIMEOUT 25)
    add_test(NAME campaign-cli COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_campaign_cli.py
        $<TARGET_FILE:tst-pool-display-tests> ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt)
    set_tests_properties(campaign-cli PROPERTIES TIMEOUT 60)
    if(NOT WIN32)
        add_test(NAME keyboard-pty COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_keyboard_pty.py
            $<TARGET_FILE:tst-pool-display-tests> ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt)
        set_tests_properties(keyboard-pty PROPERTIES TIMEOUT 45)
    endif()
    add_executable(tst-observatory-tests tests/observatory_tests.cpp src/cli/observatory.cpp src/cli/pool_telemetry.cpp src/cli/energy_accounting.cpp src/cli/aurel_thermal.cpp src/cli/aurel_installer.cpp src/cli/sha256.cpp)
    target_include_directories(tst-observatory-tests PRIVATE src/cli)
    target_link_libraries(tst-observatory-tests PRIVATE tst_stratum tst_yyjson ${CMAKE_DL_LIBS})
    add_test(NAME observatory-model COMMAND tst-observatory-tests)
    set_tests_properties(observatory-model PROPERTIES TIMEOUT 10)
    add_executable(tst-options-tests tests/options_tests.cpp)
    target_link_libraries(tst-options-tests PRIVATE tst_stratum)
    add_test(NAME cpu-worker-options COMMAND tst-options-tests)
    set_tests_properties(cpu-worker-options PROPERTIES TIMEOUT 10)
    add_executable(tst-supervisor-tests tests/supervisor_tests.cpp)
    target_link_libraries(tst-supervisor-tests PRIVATE tst_stratum)
    add_test(NAME watchdog-supervisor COMMAND tst-supervisor-tests)
    set_tests_properties(watchdog-supervisor PROPERTIES TIMEOUT 30)
    add_executable(tst-productive-health-tests tests/productive_health_tests.cpp)
    target_link_libraries(tst-productive-health-tests PRIVATE tst_stratum)
    add_test(NAME productive-health COMMAND tst-productive-health-tests)
    set_tests_properties(productive-health PROPERTIES TIMEOUT 30)
    if(Python3_Interpreter_FOUND)
        add_test(NAME release-r1-loopback-contract COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_release_r1_loopback.py)
        set_tests_properties(release-r1-loopback-contract PROPERTIES TIMEOUT 30)
    endif()
    if(NOT WIN32 AND Python3_Interpreter_FOUND)
        add_test(NAME seeda-fault-lifecycle COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_seeda_fault_lifecycle.py
            --compiler ${CMAKE_CXX_COMPILER})
        set_tests_properties(seeda-fault-lifecycle PROPERTIES TIMEOUT 180)
    endif()
    add_executable(tst-guardian-tests tests/guardian_tests.cpp src/cli/guardian.cpp src/cli/pool_telemetry.cpp src/cli/energy_accounting.cpp src/cli/aurel_thermal.cpp src/cli/aurel_installer.cpp src/cli/sha256.cpp)
    target_include_directories(tst-guardian-tests PRIVATE src/cli)
    target_link_libraries(tst-guardian-tests PRIVATE tst_stratum tst_yyjson ${CMAKE_DL_LIBS})
    add_test(NAME guardian-protection COMMAND tst-guardian-tests)
    set_tests_properties(guardian-protection PROPERTIES TIMEOUT 20)

    add_executable(tst-config-tests tests/config_tests.cpp)
    target_link_libraries(tst-config-tests PRIVATE tst_config)
    add_test(NAME configuration-schema COMMAND tst-config-tests)
    add_executable(tst-naming-tests tests/naming_tests.cpp)
    target_link_libraries(tst-naming-tests PRIVATE tst_config)
    add_test(NAME naming-transition COMMAND tst-naming-tests)
    set_tests_properties(configuration-schema PROPERTIES TIMEOUT 20)

    add_executable(tst-stats-store-tests tests/stats_store_tests.cpp src/cli/stats_store.cpp)
    target_include_directories(tst-stats-store-tests PRIVATE src/cli)
    target_link_libraries(tst-stats-store-tests PRIVATE tst_stratum tst_yyjson)
    add_test(NAME persistent-statistics COMMAND tst-stats-store-tests)
    set_tests_properties(persistent-statistics PROPERTIES TIMEOUT 20)

    add_executable(tst-history-tests tests/history_tests.cpp src/cli/stats_store.cpp)
    target_include_directories(tst-history-tests PRIVATE src/cli)
    target_link_libraries(tst-history-tests PRIVATE tst_stratum tst_yyjson)
    add_test(NAME observatory-history COMMAND tst-history-tests)
    set_tests_properties(observatory-history PROPERTIES TIMEOUT 20)

    add_executable(tst-coordinator-tests tests/coordinator_tests.cpp src/cli/coordinator.cpp
        src/cli/observatory.cpp src/cli/pool_telemetry.cpp src/cli/energy_accounting.cpp src/cli/aurel_thermal.cpp src/cli/aurel_installer.cpp src/cli/sha256.cpp)
    target_include_directories(tst-coordinator-tests PRIVATE src/cli)
    target_link_libraries(tst-coordinator-tests PRIVATE tst_stratum tst_yyjson ${CMAKE_DL_LIBS})
    add_test(NAME observatory-coordinator COMMAND tst-coordinator-tests)
    set_tests_properties(observatory-coordinator PROPERTIES TIMEOUT 10)

    add_executable(tst-observatory-standin tests/observatory_standin.cpp
        src/cli/observatory.cpp src/cli/pool_telemetry.cpp src/cli/energy_accounting.cpp src/cli/monitor_api.cpp
        src/cli/aurel_thermal.cpp src/cli/aurel_installer.cpp src/cli/sha256.cpp
        src/cli/dashboard_assets.cpp src/cli/coordinator.cpp src/cli/stats_store.cpp
        src/cli/node_monitor.cpp)
    target_include_directories(tst-observatory-standin PRIVATE src/cli)
    target_link_libraries(tst-observatory-standin PRIVATE tst_stratum tst_yyjson Threads::Threads ${CMAKE_DL_LIBS})
    add_test(NAME observatory-web COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_observatory_web.py
        $<TARGET_FILE:tst-observatory-standin>)
    set_tests_properties(observatory-web PROPERTIES TIMEOUT 60)
    add_test(NAME observatory-node COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_node_integration.py
        $<TARGET_FILE:tst-pool-display-tests> ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt)
    set_tests_properties(observatory-node PROPERTIES TIMEOUT 45)
    add_test(NAME observatory-history-cli COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_observatory_history_cli.py
        $<TARGET_FILE:tst-pool-display-tests> ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt)
    set_tests_properties(observatory-history-cli PROPERTIES TIMEOUT 45)

    add_executable(tst-keyboard-tests tests/keyboard_tests.cpp src/cli/keyboard.cpp)
    target_compile_features(tst-keyboard-tests PRIVATE cxx_std_20)
    target_include_directories(tst-keyboard-tests PRIVATE src/cli)
    target_link_libraries(tst-keyboard-tests PRIVATE Threads::Threads)
    add_test(NAME keyboard-controls COMMAND tst-keyboard-tests)
    set_tests_properties(keyboard-controls PROPERTIES TIMEOUT 10)

    add_executable(tst-console-display-tests tests/console_display_tests.cpp
        src/cli/pool_display.cpp src/cli/console_panels.cpp src/cli/pool_telemetry.cpp
        src/cli/aurel_thermal.cpp src/cli/aurel_installer.cpp
        src/cli/energy_accounting.cpp src/cli/setup_wizard.cpp src/cli/diagnostics.cpp src/cli/hardware.cpp src/cli/sha256.cpp)
    target_include_directories(tst-console-display-tests PRIVATE src/cli)
    target_link_libraries(tst-console-display-tests PRIVATE tst_config tst_stratum tst_yyjson Threads::Threads ${CMAKE_DL_LIBS})
    add_test(NAME console-display COMMAND tst-console-display-tests)
    set_tests_properties(console-display PROPERTIES TIMEOUT 20)
    add_executable(tst-selftest-fixtures-tests tests/selftest_fixtures_tests.cpp)
    target_include_directories(tst-selftest-fixtures-tests PRIVATE research/x10.17-relay/cuda)
    target_link_libraries(tst-selftest-fixtures-tests PRIVATE tst_consensus)
    add_test(NAME selftest-fixtures COMMAND tst-selftest-fixtures-tests ${swap_mainnet_fixtures})
    set_tests_properties(selftest-fixtures PROPERTIES TIMEOUT 30)

    add_test(NAME ship-build-receipt COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_ship_build.py)
    set_tests_properties(ship-build-receipt PROPERTIES TIMEOUT 10)
    add_test(NAME standalone-smoke COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_standalone.py
        $<TARGET_FILE:tst-pool-display-tests> ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt
        ${CMAKE_CURRENT_SOURCE_DIR})
    set_tests_properties(standalone-smoke PROPERTIES TIMEOUT 45)
    if(UNIX AND NOT APPLE)
        add_test(NAME launcher-dispatch-smoke COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_launcher.py ${CMAKE_CURRENT_SOURCE_DIR}
            $<TARGET_FILE:tst-pool-display-tests> $<TARGET_FILE:tst-pool-display-8g>)
        set_tests_properties(launcher-dispatch-smoke PROPERTIES TIMEOUT 90)
    endif()
    add_executable(tst-host-admission-tests tests/host_admission_tests.cpp src/cli/hardware.cpp)
    target_compile_features(tst-host-admission-tests PRIVATE cxx_std_20)
    target_include_directories(tst-host-admission-tests PRIVATE src/cli include)
    target_link_libraries(tst-host-admission-tests PRIVATE ${CMAKE_DL_LIBS})
    add_test(NAME host-admission-policy COMMAND tst-host-admission-tests)
    set_tests_properties(host-admission-policy PROPERTIES TIMEOUT 15
        LABELS "portable;sentinel;sentinel-sanitizer")
    add_test(NAME launcher-source-contract COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_launcher_contract.py ${CMAKE_CURRENT_SOURCE_DIR})
    set_tests_properties(launcher-source-contract PROPERTIES TIMEOUT 10
        LABELS "portable;sentinel")

    add_executable(tst-setup-tests tests/setup_tests.cpp
        src/cli/setup_wizard.cpp src/cli/hardware.cpp src/cli/aurel_installer.cpp
        src/cli/aurel_thermal.cpp src/cli/sha256.cpp
        src/cli/pool_telemetry.cpp src/cli/energy_accounting.cpp)
    target_include_directories(tst-setup-tests PRIVATE src/cli)
    target_link_libraries(tst-setup-tests PRIVATE tst_config tst_stratum tst_yyjson ${CMAKE_DL_LIBS})
    add_test(NAME setup-wizard-model COMMAND tst-setup-tests)
    set_tests_properties(setup-wizard-model PROPERTIES TIMEOUT 15)

    add_executable(tst-diagnostics-tests tests/diagnostics_tests.cpp
        src/cli/diagnostics.cpp src/cli/pool_telemetry.cpp src/cli/energy_accounting.cpp
        src/cli/aurel_thermal.cpp src/cli/aurel_installer.cpp
        src/cli/hardware.cpp src/cli/sha256.cpp)
    target_include_directories(tst-diagnostics-tests PRIVATE src/cli)
    target_link_libraries(tst-diagnostics-tests PRIVATE tst_config tst_stratum tst_yyjson ${CMAKE_DL_LIBS})
    add_test(NAME diagnostics-redaction COMMAND tst-diagnostics-tests)
    set_tests_properties(diagnostics-redaction PROPERTIES TIMEOUT 20)

    if(UNIX AND NOT APPLE)
        add_test(NAME setup-wizard-pty COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_setup_wizard.py $<TARGET_FILE:tst-cli> $<TARGET_FILE:tst_fake_nvml>)
        set_tests_properties(setup-wizard-pty PROPERTIES TIMEOUT 600)
        add_test(NAME setup-wizard-aurel COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_setup_wizard.py $<TARGET_FILE:tst-cli>
            $<TARGET_FILE:tst_fake_nvml> --aurel-only $<TARGET_FILE:tst_fake_nvapi>)
        set_tests_properties(setup-wizard-aurel PROPERTIES TIMEOUT 120)
    endif()
    add_test(NAME diagnostics-cli COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_diagnostics.py $<TARGET_FILE:tst-cli> ${CMAKE_CURRENT_SOURCE_DIR})
    set_tests_properties(diagnostics-cli PROPERTIES TIMEOUT 45)


    add_executable(tst-sentinel-fuzz-tests tests/sentinel_fuzz_tests.cpp)
    target_link_libraries(tst-sentinel-fuzz-tests PRIVATE tst_config tst_stratum)
    add_test(NAME sentinel-fuzz COMMAND tst-sentinel-fuzz-tests)
    set_tests_properties(sentinel-fuzz PROPERTIES TIMEOUT 60 LABELS "portable;sentinel;sentinel-sanitizer")

    if(WIN32)
        add_library(tst_fake_cuda SHARED tests/fixtures/synthetic_cuda_driver.c)
        set_target_properties(tst_fake_cuda PROPERTIES OUTPUT_NAME "tst-fake-cuda")
        add_executable(tst-miner-launcher-test
            research/x10.17-relay/cuda/ship_launcher.cpp
            src/cli/hardware.cpp src/config/config.cpp third_party/yyjson/yyjson.c)
        target_include_directories(tst-miner-launcher-test PRIVATE
            include src/cli third_party/yyjson)
        target_compile_features(tst-miner-launcher-test PRIVATE cxx_std_20)
        target_compile_definitions(tst-miner-launcher-test PRIVATE
            TST_ALLOW_SYNTHETIC_CUDA_DRIVER=1
            YYJSON_DISABLE_UTILS=1 YYJSON_DISABLE_NON_STANDARD=1
            YYJSON_DISABLE_FAST_FP_CONV=1)
        add_executable(tst-launcher-fake-solver tests/fake_launcher_solver.cpp)
        target_compile_features(tst-launcher-fake-solver PRIVATE cxx_std_20)
        add_test(NAME launcher-dispatch-windows COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_launcher_windows.py
            $<TARGET_FILE:tst-miner-launcher-test>
            $<TARGET_FILE:tst-launcher-fake-solver>
            $<TARGET_FILE:tst_fake_cuda>)
        set_tests_properties(launcher-dispatch-windows PROPERTIES TIMEOUT 60
            LABELS "portable;sentinel")
    endif()

    if(UNIX AND NOT APPLE)
        add_library(tst_fake_nvml SHARED tests/fake_nvml.cpp)
        set_target_properties(tst_fake_nvml PROPERTIES PREFIX "lib" OUTPUT_NAME "tst-fake-nvml")
        add_library(tst_fake_nvml_partial SHARED tests/fake_nvml.cpp)
        target_compile_definitions(tst_fake_nvml_partial PRIVATE FAKE_NVML_PARTIAL=1)
        set_target_properties(tst_fake_nvml_partial PROPERTIES PREFIX "lib" OUTPUT_NAME "tst-fake-nvml-partial")
        add_library(tst_fake_nvml_no_shutdown SHARED tests/fake_nvml.cpp)
        target_compile_definitions(tst_fake_nvml_no_shutdown PRIVATE FAKE_NVML_NO_SHUTDOWN=1)
        set_target_properties(tst_fake_nvml_no_shutdown PROPERTIES PREFIX "lib" OUTPUT_NAME "tst-fake-nvml-no-shutdown")
        add_library(tst_fake_nvml_no_fans SHARED tests/fake_nvml.cpp)
        target_compile_definitions(tst_fake_nvml_no_fans PRIVATE FAKE_NVML_NO_FAN_SYMBOLS=1)
        set_target_properties(tst_fake_nvml_no_fans PROPERTIES PREFIX "lib" OUTPUT_NAME "tst-fake-nvml-no-fans")

        add_library(tst_fake_nvapi SHARED tests/fake_nvapi.cpp)
        target_include_directories(tst_fake_nvapi PRIVATE src/cli)
        set_target_properties(tst_fake_nvapi PROPERTIES PREFIX "lib" OUTPUT_NAME "tst-fake-nvapi")
        add_library(tst_fake_nvapi_no_query SHARED tests/fake_nvapi.cpp)
        target_include_directories(tst_fake_nvapi_no_query PRIVATE src/cli)
        target_compile_definitions(tst_fake_nvapi_no_query PRIVATE TST_FAKE_NVAPI_NO_QUERY=1)
        set_target_properties(tst_fake_nvapi_no_query PROPERTIES PREFIX "lib" OUTPUT_NAME "tst-fake-nvapi-no-query")

        add_executable(tst-telemetry-tests tests/telemetry_tests.cpp
            src/cli/energy_accounting.cpp src/cli/pool_telemetry.cpp
            src/cli/aurel_thermal.cpp src/cli/aurel_installer.cpp src/cli/sha256.cpp
            src/cli/observatory.cpp src/cli/console_panels.cpp src/cli/pool_display.cpp)
        target_include_directories(tst-telemetry-tests PRIVATE src/cli include third_party/yyjson)
        target_link_libraries(tst-telemetry-tests PRIVATE tst_config tst_stratum tst_yyjson Threads::Threads ${CMAKE_DL_LIBS})
        add_dependencies(tst-telemetry-tests tst_fake_nvml tst_fake_nvml_partial tst_fake_nvml_no_shutdown tst_fake_nvml_no_fans)
        add_test(NAME telemetry-native-abi COMMAND tst-telemetry-tests $<TARGET_FILE:tst_fake_nvml>)
        set_tests_properties(telemetry-native-abi PROPERTIES TIMEOUT 45
            LABELS "portable;obs003b;obs003b-sanitizer")
        add_test(NAME telemetry-missing-runtime COMMAND tst-telemetry-tests --missing-runtime)
        set_tests_properties(telemetry-missing-runtime PROPERTIES TIMEOUT 20
            LABELS "portable;obs003b;obs003b-sanitizer")
        add_test(NAME telemetry-nvml-runtime COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_nvml_runtime.py
            $<TARGET_FILE:tst-telemetry-tests> $<TARGET_FILE:tst_fake_nvml>
            $<TARGET_FILE:tst_fake_nvml_partial> $<TARGET_FILE:tst_fake_nvml_no_shutdown>
            $<TARGET_FILE:tst_fake_nvml_no_fans>)
        set_tests_properties(telemetry-nvml-runtime PROPERTIES TIMEOUT 60
            LABELS "portable;obs003b;obs003b-sanitizer")
        add_dependencies(tst-setup-tests tst_fake_nvml)
        add_dependencies(tst-diagnostics-tests tst_fake_nvml)
        add_test(NAME diagnostics-fan COMMAND tst-diagnostics-tests --fan $<TARGET_FILE:tst_fake_nvml>)
        set_tests_properties(diagnostics-fan PROPERTIES TIMEOUT 30
            LABELS "portable;obs005;obs005-sanitizer")

        add_executable(tst-aurel-tests tests/aurel_thermal_tests.cpp
            src/cli/aurel_thermal.cpp src/cli/aurel_installer.cpp src/cli/sha256.cpp src/cli/pool_telemetry.cpp
            src/cli/energy_accounting.cpp src/cli/observatory.cpp
            src/cli/console_panels.cpp src/cli/pool_display.cpp src/cli/guardian.cpp)
        target_include_directories(tst-aurel-tests PRIVATE src/cli include third_party/yyjson)
        target_link_libraries(tst-aurel-tests PRIVATE tst_config tst_stratum tst_yyjson Threads::Threads ${CMAKE_DL_LIBS})
        add_dependencies(tst-aurel-tests tst_fake_nvml tst_fake_nvapi tst_fake_nvapi_no_query)
        add_test(NAME aurel-thermal-provider COMMAND tst-aurel-tests
            $<TARGET_FILE:tst_fake_nvml> $<TARGET_FILE:tst_fake_nvapi>
            $<TARGET_FILE:tst_fake_nvapi_no_query>)
        set_tests_properties(aurel-thermal-provider PROPERTIES TIMEOUT 60
            LABELS "portable;obs003d;obs003d-sanitizer")
        add_executable(tst-aurel-installer-tests tests/aurel_installer_tests.cpp
            src/cli/aurel_installer.cpp src/cli/aurel_thermal.cpp src/cli/sha256.cpp)
        target_include_directories(tst-aurel-installer-tests PRIVATE src/cli include third_party/yyjson)
        target_compile_definitions(tst-aurel-installer-tests PRIVATE
            TST_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
        target_link_libraries(tst-aurel-installer-tests PRIVATE tst_yyjson ${CMAKE_DL_LIBS})
        add_dependencies(tst-aurel-installer-tests tst_fake_nvapi)
        add_executable(tst-aurel-fetch-helper tests/aurel_fetch_helper.cpp
            src/cli/aurel_installer.cpp src/cli/aurel_thermal.cpp src/cli/sha256.cpp)
        target_include_directories(tst-aurel-fetch-helper PRIVATE src/cli include third_party/yyjson)
        target_link_libraries(tst-aurel-fetch-helper PRIVATE tst_yyjson ${CMAKE_DL_LIBS})
        add_test(NAME aurel-r1-downloader COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_aurel_r1_downloader.py
            $<TARGET_FILE:tst-aurel-fetch-helper>)
        set_tests_properties(aurel-r1-downloader PROPERTIES TIMEOUT 180
            LABELS "portable;obs003d")
        add_test(NAME aurel-installer COMMAND tst-aurel-installer-tests $<TARGET_FILE:tst_fake_nvapi>)
        set_tests_properties(aurel-installer PROPERTIES TIMEOUT 60
            LABELS "portable;obs003d")
        add_test(NAME aurel-installer-cli COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_aurel_installer.py $<TARGET_FILE:tst-cli> $<TARGET_FILE:tst_fake_nvapi>)
        set_tests_properties(aurel-installer-cli PROPERTIES TIMEOUT 45
            LABELS "portable;obs003d")

    endif()

    add_executable(tst-constellation-session-runner tests/constellation_session_runner.cpp
        src/cli/constellation_session.cpp src/constellation/constellation_worker.cpp
        src/cli/observatory.cpp src/cli/pool_telemetry.cpp src/cli/energy_accounting.cpp
        src/cli/aurel_thermal.cpp src/cli/aurel_installer.cpp src/cli/sha256.cpp
        src/cli/monitor_api.cpp src/cli/console_panels.cpp
        src/cli/pool_display.cpp src/cli/keyboard.cpp src/cli/coordinator.cpp
        src/cli/dashboard_assets.cpp src/cli/guardian.cpp src/cli/hardware.cpp)
    target_include_directories(tst-constellation-session-runner PRIVATE src/cli include third_party/yyjson)
    target_link_libraries(tst-constellation-session-runner PRIVATE
        tst_constellation_c2 tst_config tst_stratum tst_yyjson Threads::Threads ${CMAKE_DL_LIBS})
    if(WIN32)
        target_compile_definitions(tst-constellation-session-runner PRIVATE
            TST_ALLOW_SYNTHETIC_CUDA_DRIVER=1 TST_ALLOW_SYNTHETIC_NVML=1)
        target_link_libraries(tst-constellation-session-runner PRIVATE ws2_32)
    endif()
    if(WIN32)
        add_test(NAME constellation-session COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_constellation_session.py
            $<TARGET_FILE:tst-constellation-session-runner>
            $<TARGET_FILE:tst-constellation-mock-worker>
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt
            ${CMAKE_CURRENT_SOURCE_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt
            $<TARGET_FILE:tst_fake_cuda>)
    else()
        add_test(NAME constellation-session COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_constellation_session.py
            $<TARGET_FILE:tst-constellation-session-runner>
            $<TARGET_FILE:tst-constellation-mock-worker>
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt
            ${CMAKE_CURRENT_SOURCE_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt)
    endif()
    set_tests_properties(constellation-session PROPERTIES TIMEOUT 120
        LABELS "portable;obs003d")
    add_executable(tst-constellation-outage-worker tests/constellation_outage_worker.cpp
        src/constellation/constellation_worker.cpp)
    target_link_libraries(tst-constellation-outage-worker PRIVATE
        tst_constellation_c2 tst_stratum tst_yyjson Threads::Threads)
    set(TST_OUTAGE_DRIVER "")
    if(WIN32)
        set(TST_OUTAGE_DRIVER $<TARGET_FILE:tst_fake_cuda>)
    endif()
    add_test(NAME constellation-outage COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_constellation_outage.py
        $<TARGET_FILE:tst-constellation-session-runner>
        $<TARGET_FILE:tst-constellation-outage-worker>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${TST_OUTAGE_DRIVER})
    set_tests_properties(constellation-outage PROPERTIES TIMEOUT 90)
    if(WIN32)
        add_test(NAME presentation-regression COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_presentation_regression.py
            $<TARGET_FILE:tst-pool-display-tests>
            $<TARGET_FILE:tst-constellation-session-runner>
            $<TARGET_FILE:tst-constellation-mock-worker>
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt
            ${CMAKE_CURRENT_SOURCE_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt
            $<TARGET_FILE:tst_fake_cuda>)
    else()
        add_test(NAME presentation-regression COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_presentation_regression.py
            $<TARGET_FILE:tst-pool-display-tests>
            $<TARGET_FILE:tst-constellation-session-runner>
            $<TARGET_FILE:tst-constellation-mock-worker>
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt
            ${CMAKE_CURRENT_SOURCE_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276122.txt)
    endif()
    set_tests_properties(presentation-regression PROPERTIES TIMEOUT 120
        LABELS "portable;obs003d")
    add_executable(tst-constellation-fake-worker tests/constellation_fake_worker.cpp
        src/constellation/constellation_worker.cpp src/cli/hardware.cpp)
    target_include_directories(tst-constellation-fake-worker PRIVATE include src/cli)
    target_link_libraries(tst-constellation-fake-worker PRIVATE tst_constellation_c2 tst_stratum ${CMAKE_DL_LIBS})
    if(WIN32)
        add_executable(tst-constellation-worker-windows-tests tests/constellation_worker_windows_tests.cpp)
        target_include_directories(tst-constellation-worker-windows-tests PRIVATE include)
        target_link_libraries(tst-constellation-worker-windows-tests PRIVATE tst_constellation_c2 tst_stratum)
        add_test(NAME constellation-worker-ipc COMMAND tst-constellation-worker-windows-tests
            $<TARGET_FILE:tst-constellation-fake-worker>
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt)
    else()
        add_test(NAME constellation-worker-ipc COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_constellation_worker.py
            $<TARGET_FILE:tst-constellation-fake-worker>
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-mainnet-16276124.txt
            ${CMAKE_CURRENT_SOURCE_DIR})
    endif()
    set_tests_properties(constellation-worker-ipc PROPERTIES TIMEOUT 60
        LABELS "portable;obs003d")

    if(UNIX AND NOT APPLE)
        add_test(NAME sentinel-package-integrity COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_sentinel_package.py
            $<TARGET_FILE:tst-session> $<TARGET_FILE:tst-cli> ${CMAKE_CURRENT_SOURCE_DIR})
        set_tests_properties(sentinel-package-integrity PROPERTIES TIMEOUT 120 LABELS "sentinel")
        add_test(NAME sentinel-privacy COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_sentinel_privacy.py
            $<TARGET_FILE:tst-session> $<TARGET_FILE:tst-cli> ${CMAKE_CURRENT_SOURCE_DIR})
        set_tests_properties(sentinel-privacy PROPERTIES TIMEOUT 90 LABELS "sentinel")
        add_test(NAME sentinel-lifecycle COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_sentinel_lifecycle.py $<TARGET_FILE:tst-session>)
        set_tests_properties(sentinel-lifecycle PROPERTIES TIMEOUT 120 LABELS "sentinel")
    endif()

    add_test(NAME distribution-contracts COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_distribution.py)
    set_tests_properties(distribution-contracts PROPERTIES TIMEOUT 30
        LABELS "portable;sentinel")
    add_test(NAME distribution-adversarial COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_distribution_adversarial.py)
    set_tests_properties(distribution-adversarial PROPERTIES TIMEOUT 45
        LABELS "portable;sentinel")
    if(NOT WIN32)
        # Packaged-binary verification of every mandatory reliability correction
        # (synthetic tar.zst/zip packages around the CPU tst-cli; no CUDA build).
        add_test(NAME release-feature-markers COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_release_features.py
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/verify-release-features.py $<TARGET_FILE:tst-cli>)
        set_tests_properties(release-feature-markers PROPERTIES TIMEOUT 120
            LABELS "portable;sentinel")
    endif()

    set(TST_PORTABLE_TESTS
        autotune-host consensus-differential authoritative-positive-fixtures
        solver-reference synthetic-positive-regression cuda-solver-host
        cuda-backend-interface cuda-info-help cuda-disabled-cli cuda-solver-cli
        stratum-protocol constellation-ownership constellation-c2
        observatory-model productive-health cpu-worker-options watchdog-supervisor
        guardian-protection configuration-schema persistent-statistics
        observatory-history observatory-coordinator keyboard-controls
        console-display selftest-fixtures setup-wizard-model
        diagnostics-redaction sentinel-fuzz)
    foreach(_test IN LISTS TST_PORTABLE_TESTS)
        if(TEST ${_test})
            get_property(_labels TEST ${_test} PROPERTY LABELS)
            list(APPEND _labels portable)
            list(REMOVE_DUPLICATES _labels)
            set_tests_properties(${_test} PROPERTIES LABELS "${_labels}")
        endif()
    endforeach()

    set(TST_SANITIZER_TESTS
        sentinel-fuzz consensus-differential authoritative-positive-fixtures
        solver-reference synthetic-positive-regression stratum-protocol
        constellation-ownership constellation-c2 observatory-model
        cpu-worker-options watchdog-supervisor productive-health guardian-protection
        configuration-schema persistent-statistics observatory-history
        observatory-coordinator keyboard-controls console-display
        selftest-fixtures setup-wizard-model diagnostics-redaction
        cuda-backend-interface cuda-solver-host aurel-thermal-provider aurel-installer
        aurel-r1-downloader)
    foreach(_test IN LISTS TST_SANITIZER_TESTS)
        if(TEST ${_test})
            get_property(_labels TEST ${_test} PROPERTY LABELS)
            list(APPEND _labels sentinel-sanitizer)
            list(REMOVE_DUPLICATES _labels)
            set_tests_properties(${_test} PROPERTIES LABELS "${_labels}")
        endif()
    endforeach()

endif()

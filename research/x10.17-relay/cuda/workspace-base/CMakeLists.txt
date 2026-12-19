cmake_minimum_required(VERSION 3.20)
project(tst_miner VERSION 0.1.0 LANGUAGES C CXX)
# Keep executables in the binary dir root regardless of VS multi-config subdirectory.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
foreach(_cfg Release Debug RelWithDebInfo MinSizeRel)
    string(TOUPPER "${_cfg}" _CFG)
    set("CMAKE_RUNTIME_OUTPUT_DIRECTORY_${_CFG}" "${CMAKE_BINARY_DIR}")
endforeach()

add_library(tst_blake2 STATIC third_party/swap-c29/blake2b-ref.c)
target_include_directories(tst_blake2 PUBLIC third_party/swap-c29)
set_target_properties(tst_blake2 PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)

add_library(tst_consensus STATIC src/consensus/cuckaroo29s.cpp src/consensus/text.cpp)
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

add_library(tst_yyjson STATIC third_party/yyjson/yyjson.c)
target_include_directories(tst_yyjson PUBLIC third_party/yyjson)
target_compile_definitions(tst_yyjson PUBLIC YYJSON_DISABLE_WRITER=1 YYJSON_DISABLE_UTILS=1
    YYJSON_DISABLE_NON_STANDARD=1 YYJSON_DISABLE_FAST_FP_CONV=1)
set_target_properties(tst_yyjson PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
find_package(Threads REQUIRED)
add_library(tst_stratum STATIC src/stratum/protocol.cpp src/stratum/client.cpp)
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
add_executable(tst-session src/cli/session.cpp)
target_link_libraries(tst-session PRIVATE tst_stratum)

# CUDA remains optional. Kernels compile to embedded PTX; host uses only Driver API.
# OFF leaves the complete CPU build and fake-driver tests independent of CUDA.
option(TST_ENABLE_CUDA "Build NVIDIA CUDA solver (requires installed toolkit/nvcc)" OFF)
add_library(tst_cuda STATIC src/cuda/backend.cpp src/cuda/native.cpp src/cuda/solver.cpp)
target_compile_features(tst_cuda PUBLIC cxx_std_20)
set_target_properties(tst_cuda PROPERTIES CXX_EXTENSIONS NO)
target_link_libraries(tst_cuda PUBLIC tst_solver)
if(TST_ENABLE_CUDA)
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
    add_test(NAME authoritative-positive-fixtures
        COMMAND tst-consensus-tests --positive-fixture ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/swap-positive.txt)
    set_tests_properties(authoritative-positive-fixtures PROPERTIES TIMEOUT 30)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(NAME independent-arithmetic-and-cli
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_cli.py
        $<TARGET_FILE:tst-verify> $<TARGET_FILE:tst-consensus-tests>)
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
    add_test(NAME stratum-protocol COMMAND tst-stratum-tests)
    set_tests_properties(stratum-protocol PROPERTIES TIMEOUT 20)
    add_test(NAME stratum-offline-lifecycle COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_stratum.py $<TARGET_FILE:tst-session>)
    set_tests_properties(stratum-offline-lifecycle PROPERTIES TIMEOUT 45)

endif()

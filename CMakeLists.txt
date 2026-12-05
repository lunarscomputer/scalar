cmake_minimum_required(VERSION 3.20)

project(scalar LANGUAGES CXX)

find_package(Threads REQUIRED)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(SCALAR_BUILD_TESTS "Build BigInt tests and verification tools" ON)
option(SCALAR_BUILD_BENCHMARKS "Build benchmark executables" ON)
option(SCALAR_ENABLE_SANITIZERS "Build with AddressSanitizer and UBSan" OFF)
option(SCALAR_NATIVE_ARCH "Tune release builds for the host CPU (-march=native)" ON)
option(SCALAR_ENABLE_LTO "Enable link-time optimization in release builds" ON)

set(
    SCALAR_KARATSUBA_THRESHOLD "96"
    CACHE STRING "Karatsuba cutoff in base-2^32 limbs"
)

set(
    SCALAR_UNBALANCED_FACTOR "2"
    CACHE STRING "Long/short operand ratio at which multiplication chunks"
)

set(
    SCALAR_TOOM_THRESHOLD "1024"
    CACHE STRING "Maximum smaller operand size handled by Karatsuba before Toom-3"
)

set(
    SCALAR_NTT_THRESHOLD "0"
    CACHE STRING "Balanced operand size at which NTT/CRT starts (0 disables NTT)"
)

set(
    SCALAR_PARALLEL_MULTIPLY_THRESHOLD "8192"
    CACHE STRING "Toom-3 size window for four-worker products (0 disables)"
)

set(
    SCALAR_FAST_DIVISION_THRESHOLD "65536"
    CACHE STRING "Minimum divisor size in limbs for reciprocal division"
)

if(SCALAR_ENABLE_SANITIZERS)
    message(STATUS "Sanitizers enabled; forcing LTO off")
    set(SCALAR_ENABLE_LTO OFF)
endif()

function(scalar_apply_common_options target)
    target_include_directories(${target} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )

    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive-)
    else()
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Wpedantic
        )
    endif()

    if(SCALAR_ENABLE_SANITIZERS AND NOT MSVC)
        target_compile_options(${target} PRIVATE
            -fsanitize=address,undefined
            -fno-omit-frame-pointer
        )
        target_link_options(${target} PRIVATE
            -fsanitize=address,undefined
        )
    endif()
endfunction()

# ---------------------------------------------------------------------------
# Core library
# ---------------------------------------------------------------------------

add_library(scalar_core STATIC
    src/bigint.cpp
    src/fixed_point.cpp
    src/ntt.cpp
    src/pi.cpp
    src/checkpoint.cpp
)
scalar_apply_common_options(scalar_core)

target_compile_definitions(scalar_core PRIVATE
    BIGINT_KARATSUBA_THRESHOLD=${SCALAR_KARATSUBA_THRESHOLD}
    BIGINT_UNBALANCED_FACTOR=${SCALAR_UNBALANCED_FACTOR}
    BIGINT_TOOM_THRESHOLD=${SCALAR_TOOM_THRESHOLD}
    BIGINT_NTT_THRESHOLD=${SCALAR_NTT_THRESHOLD}
    BIGINT_PARALLEL_MULTIPLY_THRESHOLD=${SCALAR_PARALLEL_MULTIPLY_THRESHOLD}
    BIGINT_FAST_DIVISION_THRESHOLD=${SCALAR_FAST_DIVISION_THRESHOLD}
)

target_include_directories(scalar_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(scalar_core PUBLIC Threads::Threads)

if(CMAKE_BUILD_TYPE STREQUAL "Release" AND NOT MSVC)
    target_compile_options(scalar_core PRIVATE -O3)

    if(SCALAR_NATIVE_ARCH)
        target_compile_options(scalar_core PRIVATE -march=native)
    endif()

    if(SCALAR_ENABLE_LTO)
        target_compile_options(scalar_core PRIVATE -flto)
        target_link_options(scalar_core PRIVATE -flto)
    endif()
endif()

# ---------------------------------------------------------------------------
# Main executable
# ---------------------------------------------------------------------------

add_executable(scalar src/main.cpp)
scalar_apply_common_options(scalar)
target_link_libraries(scalar PRIVATE scalar_core)

if(CMAKE_BUILD_TYPE STREQUAL "Release" AND NOT MSVC)
    target_compile_options(scalar PRIVATE -O3)

    if(SCALAR_NATIVE_ARCH)
        target_compile_options(scalar PRIVATE -march=native)
    endif()

    if(SCALAR_ENABLE_LTO)
        target_compile_options(scalar PRIVATE -flto)
        target_link_options(scalar PRIVATE -flto)
    endif()
endif()

# ---------------------------------------------------------------------------
# Tests and verification tools
# ---------------------------------------------------------------------------

if(SCALAR_BUILD_TESTS)
    enable_testing()

    add_executable(bigint-tests tests/bigint_tests.cpp)
    scalar_apply_common_options(bigint-tests)
    target_link_libraries(bigint-tests PRIVATE scalar_core)
    add_test(NAME BigIntTests COMMAND bigint-tests)

    add_executable(bigint-stress tests/bigint_stress.cpp)
    scalar_apply_common_options(bigint-stress)
    target_link_libraries(bigint-stress PRIVATE scalar_core)
    add_test(NAME BigIntStress COMMAND bigint-stress)

    # Dedicated division-path tests with a low threshold so CI and local test
    # runs exercise reciprocal division without changing production defaults.
    foreach(target bigint-tests-fastdiv bigint-stress-fastdiv)
        if(target STREQUAL "bigint-tests-fastdiv")
            set(source tests/bigint_tests.cpp)
        else()
            set(source tests/bigint_stress.cpp)
        endif()
        add_executable(${target} ${source} src/bigint.cpp src/ntt.cpp)
        scalar_apply_common_options(${target})
        target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_compile_definitions(${target} PRIVATE
            BIGINT_KARATSUBA_THRESHOLD=${SCALAR_KARATSUBA_THRESHOLD}
            BIGINT_UNBALANCED_FACTOR=${SCALAR_UNBALANCED_FACTOR}
            BIGINT_TOOM_THRESHOLD=${SCALAR_TOOM_THRESHOLD}
            BIGINT_NTT_THRESHOLD=${SCALAR_NTT_THRESHOLD}
            BIGINT_PARALLEL_MULTIPLY_THRESHOLD=${SCALAR_PARALLEL_MULTIPLY_THRESHOLD}
            BIGINT_FAST_DIVISION_THRESHOLD=64
        )
        target_link_libraries(${target} PRIVATE Threads::Threads)
        add_test(NAME ${target} COMMAND ${target})
    endforeach()

    add_executable(math-tests tests/math_tests.cpp)
    scalar_apply_common_options(math-tests)
    target_link_libraries(math-tests PRIVATE scalar_core)
    add_test(NAME MathAndPiTests COMMAND math-tests)

    add_executable(checkpoint-tests tests/checkpoint_tests.cpp)
    scalar_apply_common_options(checkpoint-tests)
    target_link_libraries(checkpoint-tests PRIVATE scalar_core)
    add_test(NAME CheckpointAndResume COMMAND checkpoint-tests)

    add_executable(ntt-tests tests/ntt_tests.cpp src/bigint.cpp src/ntt.cpp)
    scalar_apply_common_options(ntt-tests)
    target_compile_definitions(ntt-tests PRIVATE
        BIGINT_KARATSUBA_THRESHOLD=32
        BIGINT_TOOM_THRESHOLD=64
        BIGINT_NTT_THRESHOLD=128
        BIGINT_UNBALANCED_FACTOR=2
    )
    add_test(NAME NTTDifferential COMMAND ntt-tests)

    add_executable(parallel-multiply-tests
        tests/parallel_multiply_tests.cpp src/bigint.cpp src/ntt.cpp
    )
    scalar_apply_common_options(parallel-multiply-tests)
    target_compile_definitions(parallel-multiply-tests PRIVATE
        BIGINT_KARATSUBA_THRESHOLD=32
        BIGINT_TOOM_THRESHOLD=64
        BIGINT_NTT_THRESHOLD=0
        BIGINT_PARALLEL_MULTIPLY_THRESHOLD=128
        BIGINT_UNBALANCED_FACTOR=2
    )
    target_link_libraries(parallel-multiply-tests PRIVATE Threads::Threads)
    add_test(NAME ParallelMultiplyDifferential COMMAND parallel-multiply-tests)

    add_executable(bigint-oracle tests/bigint_oracle.cpp)
    scalar_apply_common_options(bigint-oracle)
    target_link_libraries(bigint-oracle PRIVATE scalar_core)

    find_package(Python3 COMPONENTS Interpreter QUIET)

    if(Python3_Interpreter_FOUND)
        add_test(
            NAME PythonDifferential
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/verify_bigint.py
                $<TARGET_FILE:bigint-oracle>
                --seed 0x51A1A2
        )
        set_tests_properties(PythonDifferential PROPERTIES
            TIMEOUT 900
        )

        add_test(
            NAME PiReferenceVerifierSelfTest
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/verify_pi_reference.py
                --self-test
        )

        add_test(
            NAME CheckpointCli
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/checkpoint_cli_tests.py
                $<TARGET_FILE:scalar>
        )
        set_tests_properties(CheckpointCli PROPERTIES
            TIMEOUT 120
        )
    else()
        message(STATUS "Python 3 not found; Python verification tests disabled")
    endif()
endif()

# ---------------------------------------------------------------------------
# Benchmarks
# ---------------------------------------------------------------------------

if(SCALAR_BUILD_BENCHMARKS)
    add_executable(karatsuba-bench tests/karatsuba_bench.cpp)
    scalar_apply_common_options(karatsuba-bench)
    target_link_libraries(karatsuba-bench PRIVATE scalar_core)

    add_executable(multiply-bench tests/multiply_bench.cpp)
    scalar_apply_common_options(multiply-bench)
    target_link_libraries(multiply-bench PRIVATE scalar_core)
    target_compile_definitions(multiply-bench PRIVATE
        SCALAR_BENCH_ALGORITHM="hybrid"
    )

    # A second copy of the core compiled with Karatsuba disabled lets the
    # benchmark compare schoolbook and Karatsuba under identical conditions.
    add_library(scalar_core_schoolbook STATIC src/bigint.cpp)
    scalar_apply_common_options(scalar_core_schoolbook)
    target_include_directories(scalar_core_schoolbook PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
    target_compile_definitions(scalar_core_schoolbook PRIVATE
        BIGINT_KARATSUBA_THRESHOLD=${SCALAR_KARATSUBA_THRESHOLD}
        BIGINT_UNBALANCED_FACTOR=${SCALAR_UNBALANCED_FACTOR}
        BIGINT_TOOM_THRESHOLD=${SCALAR_TOOM_THRESHOLD}
        BIGINT_NTT_THRESHOLD=${SCALAR_NTT_THRESHOLD}
        BIGINT_FAST_DIVISION_THRESHOLD=${SCALAR_FAST_DIVISION_THRESHOLD}
        BIGINT_FORCE_SCHOOLBOOK=1
    )

    add_executable(multiply-bench-schoolbook tests/multiply_bench.cpp)
    scalar_apply_common_options(multiply-bench-schoolbook)
    target_link_libraries(multiply-bench-schoolbook PRIVATE scalar_core_schoolbook)
    target_compile_definitions(multiply-bench-schoolbook PRIVATE
        SCALAR_BENCH_ALGORITHM="schoolbook"
    )

    add_executable(ops-bench tests/ops_bench.cpp)
    scalar_apply_common_options(ops-bench)
    target_link_libraries(ops-bench PRIVATE scalar_core)

    # Instrumented core used by the allocation profiler.
    add_library(scalar_core_stats STATIC src/bigint.cpp src/ntt.cpp)
    scalar_apply_common_options(scalar_core_stats)
    target_include_directories(scalar_core_stats PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
    target_compile_definitions(scalar_core_stats PRIVATE
        BIGINT_KARATSUBA_THRESHOLD=${SCALAR_KARATSUBA_THRESHOLD}
        BIGINT_UNBALANCED_FACTOR=${SCALAR_UNBALANCED_FACTOR}
        BIGINT_TOOM_THRESHOLD=${SCALAR_TOOM_THRESHOLD}
        BIGINT_NTT_THRESHOLD=${SCALAR_NTT_THRESHOLD}
        BIGINT_FAST_DIVISION_THRESHOLD=${SCALAR_FAST_DIVISION_THRESHOLD}
        BIGINT_ENABLE_MUL_STATS=1
    )

    add_executable(alloc-profile tests/alloc_profile.cpp)
    scalar_apply_common_options(alloc-profile)
    target_compile_definitions(alloc-profile PRIVATE BIGINT_ENABLE_MUL_STATS=1)
    target_link_libraries(alloc-profile PRIVATE scalar_core_stats)
endif()

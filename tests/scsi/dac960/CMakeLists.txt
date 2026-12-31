# Tests of the Mylex DAC960M emulation: the driver is linked against fake
# services and run under AddressSanitizer and UndefinedBehaviorSanitizer
# where the compiler has them. Built with BUILD_TESTING=ON, or on its own:
#   cmake -S tests/scsi/dac960 -B build-dac960 && cmake --build build-dac960
#   ctest --test-dir build-dac960 --output-on-failure
cmake_minimum_required(VERSION 3.16)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(dac960_tests C)
    enable_testing()
endif()

# The test makes a temporary directory for the NVR file with POSIX calls.
if(NOT WIN32)
    add_executable(dac960_tests ../dac960_test.c)
    target_include_directories(dac960_tests PRIVATE ../../../src/include ../../../src/cpu)
    target_compile_features(dac960_tests PRIVATE c_std_11)
    target_compile_options(dac960_tests PRIVATE
        $<$<C_COMPILER_ID:GNU,Clang,AppleClang>:-Wall;-Wextra>)
    option(DAC960_TEST_SANITIZE "Run the DAC960 tests under ASan and UBSan" ON)
    if(DAC960_TEST_SANITIZE AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(dac960_tests PRIVATE
            -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
        target_link_options(dac960_tests PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME dac960 COMMAND dac960_tests)
endif()

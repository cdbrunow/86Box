if(BUILD_TESTING AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
    # LTO and section GC discard unrelated emulator code from the included
    # network.c, as for the modem tests.
    add_executable(net_latch_tests net_latch_test.c
        ../../src/indicator.c
    )
    target_include_directories(net_latch_tests PRIVATE
        ${PROJECT_SOURCE_DIR}/src/include
        ${PROJECT_BINARY_DIR}/src/include
    )
    target_compile_options(net_latch_tests PRIVATE -O1 -flto -ffunction-sections -fdata-sections)
    target_link_options(net_latch_tests PRIVATE -flto -Wl,--gc-sections)
    add_test(NAME net_latch COMMAND net_latch_tests)
endif()

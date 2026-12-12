cmake_minimum_required(VERSION 3.20)

add_executable(
    LTTngTest
    main.cpp
    TestTraceLogging.cpp
    TestTraceLogging.c)

target_link_libraries(
    LTTngTest
    PRIVATE
    tracelogging
    # lttng-ust-common # Needed for LTTNG 2.13+
    )

add_test(NAME LTTngTest COMMAND LTTngTest)

set (failRegex "Error" "Fail")
set_property (TEST LTTngTest
              PROPERTY FAIL_REGULAR_EXPRESSION "${failRegex}")

# Correctness tests for the UTF helpers shared by the event probe and benchmark.
add_executable(TestUtf TestUtf.c)
target_include_directories(TestUtf PRIVATE ${PROJECT_SOURCE_DIR}/src)
add_test(NAME TestUtf COMMAND TestUtf)

# Standalone benchmark for the UTF-16/UTF-32 event-probe path.
# Not registered with CTest: it prints measurements and is meant to be run
# manually (see LTTng/test/bench/BenchUtf.c).
add_executable(BenchUtf bench/BenchUtf.c)
target_include_directories(BenchUtf PRIVATE ${PROJECT_SOURCE_DIR}/src)

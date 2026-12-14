find_package(GTest REQUIRED)
include(GoogleTest)

set(TARGET_NAME ipcTests)

add_executable(${TARGET_NAME}
    testPipe.cpp
    testSharedMemory.cpp
    testProcess.cpp
)

# testProcess.cpp supplies main() on Windows (to intercept the --report-handle self-re-exec
# child mode before GoogleTest runs), so link gtest (not gtest_main) there. On all other
# platforms, gtest_main supplies main().
if(WIN32)
    target_link_libraries(${TARGET_NAME} PRIVATE GTest::gtest usdIpc)
else()
    target_link_libraries(${TARGET_NAME} PRIVATE GTest::gtest GTest::gtest_main usdIpc)
endif()

set_target_properties(${TARGET_NAME} PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
)

add_test(NAME ${TARGET_NAME} COMMAND ${TARGET_NAME})

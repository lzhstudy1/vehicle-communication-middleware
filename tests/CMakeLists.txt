add_executable(vcm_tests
    test_logger.cpp
    test_signal_database.cpp
    test_isotp_sender.cpp
    test_ring_buffer.cpp
    test_Isotp_receive.cpp
    test_Uds_server.cpp
    test_DTC_manager.cpp
    test_can_socket.cpp
    test_Task_Scheduler.cpp
    test_mock.cpp
)

target_link_libraries(vcm_tests PRIVATE 
    vcm_core 
    GTest::gtest_main
)

if(ENABLE_COVERAGE)
    target_compile_options(vcm_tests PRIVATE --coverage -O0 -g)
    target_link_options(vcm_tests PRIVATE --coverage)
endif()


target_compile_options(vcm_tests PRIVATE
    -Wall -Wextra -Wpedantic
)

if(ENABLE_TSAN)
    target_compile_options(vcm_tests PRIVATE -fsanitize=thread -g)
endif()


target_compile_definitions(vcm_tests PRIVATE 
    TEST_DATA_DIR="${CMAKE_SOURCE_DIR}/config"
)

# 注册到 ctest。TSAN 构建必须关掉本进程 ASLR 才能跑：Ubuntu 默认 PIE +
# vm.mmap_rnd_bits=32 会让 libtsan 在 main() 之前就 FATAL "unexpected memory mapping"
# 并 exit=66，看起来像用例失败，实际一行代码都没跑。把 setarch -R 固化成命令前缀，
# 避免依赖人工记忆（裸跑 ./tests/vcm_tests 依旧会中招）。
if(ENABLE_TSAN)
    add_test(NAME vcm_tests
             COMMAND setarch ${CMAKE_SYSTEM_PROCESSOR} -R $<TARGET_FILE:vcm_tests>)
else()
    add_test(NAME vcm_tests COMMAND $<TARGET_FILE:vcm_tests>)
endif()


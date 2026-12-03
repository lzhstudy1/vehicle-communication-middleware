add_executable(vcm_tests
    test_logger.cpp
    test_signal_database.cpp
    test_isotp_sender.cpp
    test_Isotp_receive.cpp
    test_Uds_server.cpp
    test_DTC_manager.cpp
    test_can_socket.cpp
    test_Task_Scheduler.cpp
    test_mock.cpp
    test_CanDispatcher.cpp
)

# 只有生成头存在时才编这个用例，否则 -DGENERATE_SIGNALS=OFF 会因
# #include "can_signals.hpp" 找不到而编译失败。
if(VCM_GENERATED_INCLUDE_DIR)
    target_sources(vcm_tests PRIVATE test_generated_header.cpp)
endif()

target_link_libraries(vcm_tests PRIVATE 
    vcm_core 
    GTest::gtest_main
)

# 生成头文件（can_signals.hpp）由根 CMake 的 GENERATE_SIGNALS 产出；
# 这里只负责：目标依赖它、并把生成目录加进 include 路径。
if(VCM_GENERATED_INCLUDE_DIR)
    add_dependencies(vcm_tests generate_signals)
    target_include_directories(vcm_tests PRIVATE ${VCM_GENERATED_INCLUDE_DIR})
endif()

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


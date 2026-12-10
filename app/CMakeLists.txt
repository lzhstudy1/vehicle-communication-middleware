add_executable(vcm_app main.cpp)
add_executable(vcm_client vcm_client.cpp)

target_link_libraries(vcm_app PRIVATE vcm_core)
target_link_libraries(vcm_client PRIVATE vcm_core)

if(ENABLE_TSAN)
    # vcm_core 只把 -fsanitize=thread 作为 INTERFACE 链接选项传出来，
    # 自己的编译选项是 PRIVATE —— 所以 app 侧必须自己插桩，
    # 否则 main.cpp 里的主线循环/线程创建对 TSAN 是不可见的。
    target_compile_options(vcm_app PRIVATE -fsanitize=thread -g)
    target_link_options(vcm_app PRIVATE -fsanitize=thread)
    target_compile_options(vcm_client PRIVATE -fsanitize=thread -g)
    target_link_options(vcm_client PRIVATE -fsanitize=thread)
endif()

if(ENABLE_COVERAGE)
    target_compile_options(vcm_app PRIVATE --coverage -O0 -g)
    target_link_options(vcm_app PRIVATE --coverage)
    target_compile_options(vcm_client PRIVATE --coverage -O0 -g)
    target_link_options(vcm_client PRIVATE --coverage)
endif()

target_compile_options(vcm_app PRIVATE 
     -Wall -Wextra -Wpedantic
     )
     target_compile_options(vcm_client PRIVATE 
     -Wall -Wextra -Wpedantic
     )
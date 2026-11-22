cmake_minimum_required(VERSION 3.16)

project(vcm CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
   set(CMAKE_BUILD_TYPE Debug)
endif()

option(BUILD_TESTS     "build unit tests" ON)
option(GENERATE_JSON   "Run Python script to generate vehicle.json" OFF)
option(ENABLE_TSAN     "Enable ThreadSanitizer" OFF)
option(ENABLE_COVERAGE "Enable Coverage" OFF)

if(ENABLE_TSAN AND ENABLE_COVERAGE)
    message(FATAL_ERROR "ENABLE_TSAN 与 ENABLE_COVERAGE 不能同时开启（插桩冲突）")
endif()

# ↓ 必须全局：否则 tests/app 不插桩，TSAN 只看到一半代码
if(ENABLE_TSAN)
    add_compile_options(-fsanitize=thread -g)
    add_link_options(-fsanitize=thread)
endif()

find_package(Threads REQUIRED)

include(FetchContent)

FetchContent_Declare(
   nlohmann_json
   GIT_REPOSITORY https://github.com/nlohmann/json.git
   GIT_TAG v3.11.3
)
FetchContent_MakeAvailable(nlohmann_json)

if(BUILD_TESTS)
    FetchContent_Declare(
         googletest
         GIT_REPOSITORY https://github.com/google/googletest.git
         GIT_TAG v1.14.0
    )
    FetchContent_MakeAvailable(googletest)
endif()

if(GENERATE_JSON)
   find_package(Python3 COMPONENTS Interpreter REQUIRED)
   add_custom_command(
      OUTPUT ${CMAKE_SOURCE_DIR}/config/vehicle.json
      COMMAND ${Python3_EXECUTABLE}
              ${CMAKE_SOURCE_DIR}/scripts/dbc_to_json.py
              ${CMAKE_SOURCE_DIR}/config/vehicle.dbc
              ${CMAKE_SOURCE_DIR}/config/vehicle.json
      DEPENDS
              ${CMAKE_SOURCE_DIR}/scripts/dbc_to_json.py
              ${CMAKE_SOURCE_DIR}/config/vehicle.dbc
      COMMENT "Generate vehicle.json from vehicle.dbc"
      VERBATIM
   )
   add_custom_target(generate_json ALL DEPENDS ${CMAKE_SOURCE_DIR}/config/vehicle.json)
endif()

# ---- 目标定义顺序：被依赖的 src 必须先于 tests / app ----
add_subdirectory(src)
add_subdirectory(app)

if(BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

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


if(ENABLE_TSAN)
    add_compile_options(-fsanitize=thread -g)
    add_link_options(-fsanitize=thread)
endif()

find_package(Threads REQUIRED)

include(FetchContent)


# 删多少个 build 目录都不用再下载。首次准备：scripts/fetch_deps.sh
set(VCM_DEPS_CACHE "${CMAKE_SOURCE_DIR}/.deps" CACHE PATH "第三方依赖源码缓存目录")

foreach(_dep nlohmann_json googletest)
    string(TOUPPER "${_dep}" _dep_upper)
    if(EXISTS "${VCM_DEPS_CACHE}/${_dep}-src/CMakeLists.txt")
        set(FETCHCONTENT_SOURCE_DIR_${_dep_upper} "${VCM_DEPS_CACHE}/${_dep}-src"
            CACHE PATH "复用本地缓存的 ${_dep} 源码（不联网）" FORCE)
        message(STATUS "依赖 ${_dep}: 使用本地缓存 ${VCM_DEPS_CACHE}/${_dep}-src")
    elseif(DEFINED FETCHCONTENT_SOURCE_DIR_${_dep_upper}
           AND NOT EXISTS "${FETCHCONTENT_SOURCE_DIR_${_dep_upper}}")
        # 缓存里残留着指向已删除目录的路径（rm -rf build 的后果），清掉它
        message(STATUS "依赖 ${_dep}: 清除失效的 FETCHCONTENT_SOURCE_DIR 缓存")
        unset(FETCHCONTENT_SOURCE_DIR_${_dep_upper} CACHE)
    endif()
endforeach()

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


option(GENERATE_SIGNALS "Run Python script to generate can_signals.hpp" ON)
if(GENERATE_SIGNALS)
   find_package(Python3 COMPONENTS Interpreter REQUIRED)
   set(VCM_GEN_DIR ${CMAKE_BINARY_DIR}/generated)
   add_custom_command(
      OUTPUT ${VCM_GEN_DIR}/can_signals.hpp
      COMMAND ${CMAKE_COMMAND} -E make_directory ${VCM_GEN_DIR}
      COMMAND ${Python3_EXECUTABLE}
              ${CMAKE_SOURCE_DIR}/scripts/dbc_generator.py
              ${CMAKE_SOURCE_DIR}/config/vehicle.dbc
              ${VCM_GEN_DIR}/can_signals.hpp
      DEPENDS
              ${CMAKE_SOURCE_DIR}/scripts/dbc_generator.py
              ${CMAKE_SOURCE_DIR}/config/vehicle.dbc
      COMMENT "Generate can_signals.hpp from vehicle.dbc"
      VERBATIM
   )
   add_custom_target(generate_signals ALL DEPENDS ${VCM_GEN_DIR}/can_signals.hpp)
   set(VCM_GENERATED_INCLUDE_DIR ${VCM_GEN_DIR} CACHE INTERNAL "generated headers include dir")
else()
   unset(VCM_GENERATED_INCLUDE_DIR CACHE)
endif()

# ---- 目标定义顺序：被依赖的 src 必须先于 tests / app ----
add_subdirectory(src)
add_subdirectory(app)

if(BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

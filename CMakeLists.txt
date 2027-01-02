# SPDX-License-Identifier: MIT

cmake_minimum_required(VERSION 3.25)

project(
  xynthex-cpp
  VERSION 0.11.3
  DESCRIPTION "Official C++23 client library for the Xynthex exchange gateways"
  LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(XYNTHEX_BUILD_TESTS "Build the xynthex-cpp CTest unit test suite" ON)
option(XYNTHEX_WARNINGS_AS_ERRORS "Treat compiler warnings as errors (-Werror)" OFF)

if(APPLE AND EXISTS "/opt/homebrew/opt/openssl@3")
  list(PREPEND CMAKE_PREFIX_PATH "/opt/homebrew/opt/openssl@3")
endif()
if(APPLE AND EXISTS "/opt/homebrew/opt/nlohmann-json")
  list(PREPEND CMAKE_PREFIX_PATH "/opt/homebrew/opt/nlohmann-json")
endif()

find_package(OpenSSL REQUIRED)

include(FetchContent)
FetchContent_Declare(
  nlohmann_json
  GIT_REPOSITORY https://github.com/nlohmann/json.git
  GIT_TAG v3.11.3
  GIT_SHALLOW TRUE
  FIND_PACKAGE_ARGS 3.11
)
FetchContent_MakeAvailable(nlohmann_json)

add_library(
  xynthex STATIC
  src/types.cpp
  src/tls.cpp
  src/rest.cpp
  src/auth.cpp
  src/ws.cpp
  src/trading.cpp
  src/fix.cpp
  src/sbe.cpp
  src/book.cpp
)
add_library(xynthex::xynthex ALIAS xynthex)

target_include_directories(
  xynthex
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_link_libraries(
  xynthex
  PUBLIC
    OpenSSL::SSL
    OpenSSL::Crypto
    nlohmann_json::nlohmann_json
)

set(XYNTHEX_COMPILE_WARNINGS -Wall -Wextra -Wpedantic)
if(XYNTHEX_WARNINGS_AS_ERRORS)
  list(APPEND XYNTHEX_COMPILE_WARNINGS -Werror)
endif()

target_compile_options(
  xynthex
  PRIVATE
    ${XYNTHEX_COMPILE_WARNINGS}
)

if(XYNTHEX_BUILD_TESTS)
  enable_testing()

  set(XYNTHEX_TEST_TARGETS
    test_types
    test_rest
    test_auth
    test_ws
    test_trading
    test_fix
    test_sbe
    test_book
  )

  foreach(test_name IN LISTS XYNTHEX_TEST_TARGETS)
    add_executable(${test_name} tests/${test_name}.cpp)
    target_link_libraries(${test_name} PRIVATE xynthex::xynthex)
    target_compile_options(${test_name} PRIVATE ${XYNTHEX_COMPILE_WARNINGS})
    add_test(NAME ${test_name} COMMAND ${test_name})
  endforeach()
endif()

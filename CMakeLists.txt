cmake_minimum_required(VERSION 3.20)
project(backstitch CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(BGR_TSAN "Build with ThreadSanitizer" OFF)
option(BGR_ASAN "Build with AddressSanitizer and UBSan" OFF)
option(BGR_NATIVE "Tune for the build machine (-march/-mcpu=native)" OFF)
option(BGR_WERROR "Treat warnings as errors" ON)
option(BGR_TESTS "Build unit tests" ON)

if(BGR_TSAN AND BGR_ASAN)
  message(FATAL_ERROR "BGR_TSAN and BGR_ASAN cannot be combined")
endif()

set(BGR_WARN -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
if(BGR_WERROR)
  list(APPEND BGR_WARN -Werror)
endif()

set(BGR_EXTRA_FLAGS "")
if(BGR_NATIVE)
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
    list(APPEND BGR_EXTRA_FLAGS -mcpu=native)
  else()
    list(APPEND BGR_EXTRA_FLAGS -march=native)
  endif()
endif()
if(BGR_TSAN)
  list(APPEND BGR_EXTRA_FLAGS -fsanitize=thread -g -O1)
  add_link_options(-fsanitize=thread)
endif()
if(BGR_ASAN)
  list(APPEND BGR_EXTRA_FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer -g -O1)
  add_link_options(-fsanitize=address,undefined)
endif()
add_compile_options(${BGR_EXTRA_FLAGS})

# Recorded in every run's meta.json.
string(TOUPPER "${CMAKE_BUILD_TYPE}" BGR_BT)
string(REPLACE ";" " " BGR_EXTRA_STR "${BGR_EXTRA_FLAGS}")
set(BGR_BUILD_FLAGS "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} | ${CMAKE_BUILD_TYPE} | ${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${BGR_BT}} ${BGR_EXTRA_STR} | tsan=${BGR_TSAN} asan=${BGR_ASAN} native=${BGR_NATIVE}")

include(FetchContent)
FetchContent_Declare(json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(json)

find_package(Threads REQUIRED)

set(BGR_ALL_SOURCES
  src/bgr/dataset_io.cpp
  src/bgr/index.cpp
  src/bgr/prune.cpp
  src/bgr/groundtruth.cpp
  src/bgr/meta.cpp
  src/bgr/repair/locate.cpp
  src/bgr/repair/salc.cpp
  src/bgr/repair/wolverine.cpp
  src/bgr/repair/repairer.cpp
  src/bgr/pipeline/engine.cpp
  src/bgr/bench/trace.cpp
  src/bgr/bench/config.cpp
  src/bgr/bench/runner.cpp
)
set(BGR_SOURCES "")
foreach(f ${BGR_ALL_SOURCES})
  if(EXISTS ${CMAKE_SOURCE_DIR}/${f})
    list(APPEND BGR_SOURCES ${f})
  endif()
endforeach()
add_library(bgr ${BGR_SOURCES})
target_include_directories(bgr PUBLIC src)
target_compile_options(bgr PRIVATE ${BGR_WARN})
target_compile_definitions(bgr PRIVATE
  BGR_BUILD_FLAGS="${BGR_BUILD_FLAGS}"
  BGR_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(bgr PUBLIC Threads::Threads nlohmann_json::nlohmann_json)

foreach(tool bgr_static bgr_gt bgr_trace bgr_run bgr_delete_check)
  if(NOT EXISTS ${CMAKE_SOURCE_DIR}/tools/${tool}.cpp)
    continue()
  endif()
  add_executable(${tool} tools/${tool}.cpp)
  target_compile_options(${tool} PRIVATE ${BGR_WARN})
  target_link_libraries(${tool} PRIVATE bgr)
endforeach()

if(BGR_TESTS)
  FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
    URL_HASH SHA256=7b42b4d6ed48810c5362c265a17faebe90dc2373c885e5216439d37927f02926
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
  enable_testing()
  include(GoogleTest)
  set(BGR_TEST_SOURCES "")
  foreach(f test_io_distance test_index test_prune test_repair test_pipeline test_trace)
    if(EXISTS ${CMAKE_SOURCE_DIR}/tests/${f}.cpp)
      list(APPEND BGR_TEST_SOURCES tests/${f}.cpp)
    endif()
  endforeach()
  add_executable(bgr_tests ${BGR_TEST_SOURCES})
  target_compile_options(bgr_tests PRIVATE ${BGR_WARN})
  target_link_libraries(bgr_tests PRIVATE bgr GTest::gtest_main)
  gtest_discover_tests(bgr_tests DISCOVERY_MODE PRE_TEST DISCOVERY_TIMEOUT 60 PROPERTIES LABELS unit)

  if(EXISTS ${CMAKE_SOURCE_DIR}/tests/stress.cpp)
    add_executable(bgr_stress tests/stress.cpp)
    target_compile_options(bgr_stress PRIVATE ${BGR_WARN})
    target_link_libraries(bgr_stress PRIVATE bgr)
    add_test(NAME stress_short COMMAND bgr_stress --seconds 10 --n 5000)
    set_tests_properties(stress_short PROPERTIES LABELS stress TIMEOUT 300)
  endif()
endif()

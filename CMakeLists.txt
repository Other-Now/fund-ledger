cmake_minimum_required(VERSION 3.20)
project(fund_ledger CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(FL_SANITIZE "" CACHE STRING "address or thread")
if(FL_SANITIZE STREQUAL "address")
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
  add_link_options(-fsanitize=address,undefined)
elseif(FL_SANITIZE STREQUAL "thread")
  add_compile_options(-fsanitize=thread)
  add_link_options(-fsanitize=thread)
endif()

find_package(SQLite3 REQUIRED)
find_package(Threads REQUIRED)
add_compile_options(-Wall -Wextra)

add_library(fl_core STATIC
  src/core/money.cpp src/core/calendar.cpp src/core/events.cpp src/core/fault.cpp
  src/ta/domain.cpp
  src/accounting/accounting.cpp
  src/store/sqlite.cpp src/store/store.cpp
  src/app/fund_service.cpp src/app/recon.cpp src/app/scenario.cpp)
target_include_directories(fl_core PUBLIC src)
target_link_libraries(fl_core PUBLIC SQLite::SQLite3 Threads::Threads)

add_executable(fundledger tools/fundledger.cpp)
target_link_libraries(fundledger fl_core)

add_executable(fl_tests tests/test_main.cpp)
target_link_libraries(fl_tests fl_core)

add_executable(intake_bench bench/intake_bench.cpp)
target_link_libraries(intake_bench fl_core)

add_executable(cutoff_race bench/cutoff_race.cpp)
target_link_libraries(cutoff_race fl_core)

enable_testing()
add_test(NAME unit COMMAND fl_tests)

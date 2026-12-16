cmake_minimum_required(VERSION 3.20)
project(http_server VERSION 1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)
find_package(nlohmann_json CONFIG QUIET)
if(NOT TARGET nlohmann_json::nlohmann_json)
    find_path(NLOHMANN_JSON_INCLUDE_DIR nlohmann/json.hpp)
    if(NOT NLOHMANN_JSON_INCLUDE_DIR)
        message(FATAL_ERROR "nlohmann/json.hpp is required (install nlohmann-json3-dev)")
    endif()
endif()

add_executable(server
    src/main.cpp
    src/storage/Storage.cpp
    src/http/HttpParser.cpp
    src/server/Router.cpp
)
target_include_directories(server PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(server PRIVATE Threads::Threads)
if(TARGET nlohmann_json::nlohmann_json)
    target_link_libraries(server PRIVATE nlohmann_json::nlohmann_json)
else()
    target_include_directories(server PRIVATE ${NLOHMANN_JSON_INCLUDE_DIR})
endif()

include(CTest)
if(BUILD_TESTING)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit_tests.cpp")
        add_executable(unit_tests
            tests/unit_tests.cpp
            src/storage/Storage.cpp
            src/http/HttpParser.cpp
        )
        target_include_directories(unit_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
        target_link_libraries(unit_tests PRIVATE Threads::Threads)
        add_test(NAME unit_tests COMMAND unit_tests)
    endif()

    find_package(GTest QUIET)
    if(GTest_FOUND)
        include(GoogleTest)
        foreach(test_name IN ITEMS storage_tests parser_tests router_tests)
            if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/${test_name}.cpp")
                set(test_sources "tests/${test_name}.cpp")
                if(test_name STREQUAL "storage_tests")
                    list(APPEND test_sources src/storage/Storage.cpp)
                elseif(test_name STREQUAL "parser_tests")
                    list(APPEND test_sources src/http/HttpParser.cpp)
                else()
                    list(APPEND test_sources src/server/Router.cpp src/storage/Storage.cpp)
                endif()
                add_executable(${test_name} ${test_sources})
                target_include_directories(${test_name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
                target_link_libraries(${test_name} PRIVATE GTest::gtest_main Threads::Threads)
                if(TARGET nlohmann_json::nlohmann_json)
                    target_link_libraries(${test_name} PRIVATE nlohmann_json::nlohmann_json)
                else()
                    target_include_directories(${test_name} PRIVATE ${NLOHMANN_JSON_INCLUDE_DIR})
                endif()
                gtest_discover_tests(${test_name})
            endif()
        endforeach()
    endif()
endif()

cmake_minimum_required(VERSION 3.16)
project(cordis_c VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(CORDIS_SOURCES
    src/context.c
    src/events.c
    src/fiber.c
    src/service.c
    src/component.c
)

add_library(cordis STATIC ${CORDIS_SOURCES})
add_library(cordis::cordis ALIAS cordis)
target_include_directories(cordis
    PUBLIC  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:include>
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)
if(MSVC)
    target_compile_options(cordis PRIVATE /W4)
    target_compile_definitions(cordis PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(cordis PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(CORDIS_BUILD_TESTS "Build the cordis test executable" ON)
option(CORDIS_BUILD_EXAMPLES "Build the cordis examples" ON)

if(CORDIS_BUILD_TESTS)
    enable_testing()
    file(GLOB CORDIS_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/*.c)
    foreach(test_source ${CORDIS_TEST_SOURCES})
        get_filename_component(test_name ${test_source} NAME_WE)
        add_executable(${test_name} ${test_source})
        target_link_libraries(${test_name} PRIVATE cordis::cordis)
        if(MSVC)
            target_compile_options(${test_name} PRIVATE /W4)
            target_compile_definitions(${test_name} PRIVATE _CRT_SECURE_NO_WARNINGS)
        else()
            target_compile_options(${test_name} PRIVATE -Wall -Wextra -Wpedantic)
        endif()
        add_test(NAME ${test_name} COMMAND ${test_name})
    endforeach()
endif()

if(CORDIS_BUILD_EXAMPLES)
    add_executable(cordis_basic examples/basic.c)
    target_link_libraries(cordis_basic PRIVATE cordis::cordis)
    set_target_properties(cordis_basic PROPERTIES OUTPUT_NAME basic)
    if(MSVC)
        target_compile_options(cordis_basic PRIVATE /W4)
        target_compile_definitions(cordis_basic PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(cordis_basic PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

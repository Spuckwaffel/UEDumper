cmake_minimum_required(VERSION 3.28)
project(MDK VERSION 2.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    if (WIN32)
        set(MDK_OUTPUT_PLATFORM Windows)
    else ()
        set(MDK_OUTPUT_PLATFORM Linux)
    endif ()

    set(MDK_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/Output/${MDK_OUTPUT_PLATFORM}/$<IF:$<CONFIG:Debug>,Debug,Release>")
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${MDK_OUTPUT_DIRECTORY}")
endif ()

set(MDK_GENERATED_DIRECTORY "" CACHE PATH "Folder that holds a generated MDKImports.h")

if (NOT MDK_GENERATED_DIRECTORY AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/MDKImports.h")
    set(MDK_GENERATED_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endif ()

add_subdirectory(Library)

if (MDK_GENERATED_DIRECTORY)
    add_subdirectory(Test)
else ()
    message(STATUS "MDK: no generated MDK found, building the library only. Set MDK_GENERATED_DIRECTORY to build MDKTest.")
endif ()

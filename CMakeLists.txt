cmake_minimum_required(VERSION 3.28)

project(UEDumper VERSION 2.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(UEDUMPER_FETCH_DEPENDENCIES "Download and build SDL3, FreeType and zlib even if installed copies are found (Linux)" OFF)
set(UEDUMPER_SDL3_VERSION "3.4.20" CACHE STRING "SDL3 release used when SDL3 is downloaded")
set(UEDUMPER_FREETYPE_VERSION "2-15-0" CACHE STRING "FreeType tag (VER-<version>) used when FreeType is downloaded")
set(UEDUMPER_ZLIB_VERSION "1.4" CACHE STRING "zlib release used when zlib is downloaded")
set(UEDUMPER_ZLIB_SHA256 "02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584" CACHE STRING "SHA-256 of the zlib release archive")
set(UEDUMPER_CAPSTONE_VERSION "5.0.6" CACHE STRING "Capstone release tag used to decode the game's code while searching for offsets")

if (NOT WIN32 AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "UEDumper builds for Windows and Linux only")
endif ()

if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_program(UEDUMPER_MOLD mold)

    if (UEDUMPER_MOLD)
        add_link_options(-fuse-ld=mold)
    endif ()
endif ()

find_package(Threads REQUIRED)

add_subdirectory(ThirdParty)

file(GLOB_RECURSE UEDUMPER_CORE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/Source/Core/*.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Core/*.hpp"
)

file(GLOB_RECURSE UEDUMPER_MDK_TEMPLATE_FILES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/Resources/MDK/*")

set(UEDUMPER_MDK_TEMPLATE_SOURCE "${CMAKE_BINARY_DIR}/Generated/MdkTemplateFiles.cpp")

add_custom_command(
    OUTPUT "${UEDUMPER_MDK_TEMPLATE_SOURCE}"
    COMMAND ${CMAKE_COMMAND}
        -DEMBED_ROOT=${CMAKE_SOURCE_DIR}/Resources/MDK
        -DEMBED_OUTPUT=${UEDUMPER_MDK_TEMPLATE_SOURCE}
        -DEMBED_HEADER=Core/Export/MdkTemplate.hpp
        -DEMBED_NAMESPACE=MdkTemplate
        -P "${CMAKE_SOURCE_DIR}/CMake/EmbedFiles.cmake"
    DEPENDS ${UEDUMPER_MDK_TEMPLATE_FILES} "${CMAKE_SOURCE_DIR}/CMake/EmbedFiles.cmake"
    COMMENT "Embedding the MDK project template"
    VERBATIM
)

file(GLOB_RECURSE UEDUMPER_SDK_TEMPLATE_FILES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/Resources/SDK/*")

set(UEDUMPER_SDK_TEMPLATE_SOURCE "${CMAKE_BINARY_DIR}/Generated/SdkTemplateFiles.cpp")

add_custom_command(
    OUTPUT "${UEDUMPER_SDK_TEMPLATE_SOURCE}"
    COMMAND ${CMAKE_COMMAND}
        -DEMBED_ROOT=${CMAKE_SOURCE_DIR}/Resources/SDK
        -DEMBED_OUTPUT=${UEDUMPER_SDK_TEMPLATE_SOURCE}
        -DEMBED_HEADER=Core/Export/SdkTemplate.hpp
        -DEMBED_NAMESPACE=SdkTemplate
        -P "${CMAKE_SOURCE_DIR}/CMake/EmbedFiles.cmake"
    DEPENDS ${UEDUMPER_SDK_TEMPLATE_FILES} "${CMAKE_SOURCE_DIR}/CMake/EmbedFiles.cmake"
    COMMENT "Embedding the SDK project template"
    VERBATIM
)

file(GLOB_RECURSE UEDUMPER_LANGUAGE_TEMPLATE_FILES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/Resources/Languages/*")

set(UEDUMPER_LANGUAGE_TEMPLATE_SOURCE "${CMAKE_BINARY_DIR}/Generated/LanguageTemplateFiles.cpp")

add_custom_command(
    OUTPUT "${UEDUMPER_LANGUAGE_TEMPLATE_SOURCE}"
    COMMAND ${CMAKE_COMMAND}
        -DEMBED_ROOT=${CMAKE_SOURCE_DIR}/Resources/Languages
        -DEMBED_OUTPUT=${UEDUMPER_LANGUAGE_TEMPLATE_SOURCE}
        -DEMBED_HEADER=Core/Export/Languages/LanguageTemplate.hpp
        -DEMBED_NAMESPACE=LanguageTemplate
        -P "${CMAKE_SOURCE_DIR}/CMake/EmbedFiles.cmake"
    DEPENDS ${UEDUMPER_LANGUAGE_TEMPLATE_FILES} "${CMAKE_SOURCE_DIR}/CMake/EmbedFiles.cmake"
    COMMENT "Embedding the Rust, C# and Lua project templates"
    VERBATIM
)

add_library(uedumper_core STATIC ${UEDUMPER_CORE_SOURCES} "${UEDUMPER_MDK_TEMPLATE_SOURCE}" "${UEDUMPER_SDK_TEMPLATE_SOURCE}" "${UEDUMPER_LANGUAGE_TEMPLATE_SOURCE}")

source_group(TREE "${CMAKE_SOURCE_DIR}/Source" PREFIX "Source" FILES ${UEDUMPER_CORE_SOURCES})

target_include_directories(uedumper_core PUBLIC "${CMAKE_SOURCE_DIR}/Source")

target_compile_definitions(uedumper_core PUBLIC UEDUMPER_VERSION="${PROJECT_VERSION}")

target_link_libraries(uedumper_core
    PUBLIC
        uedumper_aes
        Threads::Threads
    PRIVATE
        uedumper_toml
        uedumper_json
        uedumper_capstone
        uedumper_zlib
)

if (WIN32)
    target_compile_definitions(uedumper_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif ()

if (WIN32)
    target_link_libraries(uedumper_core PRIVATE winhttp ws2_32)
else ()
    find_package(CURL REQUIRED)
    target_link_libraries(uedumper_core PRIVATE CURL::libcurl)
endif ()

if (MSVC)
    target_compile_options(uedumper_core PUBLIC /utf-8 /permissive- /Zc:__cplusplus /MP)
endif ()

file(GLOB_RECURSE UEDUMPER_SCRIPT_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/Source/Script/*.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Script/*.hpp"
)

add_library(uedumper_script STATIC ${UEDUMPER_SCRIPT_SOURCES})

source_group(TREE "${CMAKE_SOURCE_DIR}/Source" PREFIX "Source" FILES ${UEDUMPER_SCRIPT_SOURCES})

target_link_libraries(uedumper_script PUBLIC uedumper_core PRIVATE uedumper_sol)

file(GLOB_RECURSE UEDUMPER_MCP_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/Source/Mcp/*.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Mcp/*.hpp"
)

add_library(uedumper_mcp STATIC ${UEDUMPER_MCP_SOURCES})

source_group(TREE "${CMAKE_SOURCE_DIR}/Source" PREFIX "Source" FILES ${UEDUMPER_MCP_SOURCES})

target_link_libraries(uedumper_mcp PUBLIC uedumper_core uedumper_script uedumper_json PRIVATE uedumper_httplib)

file(GLOB_RECURSE UEDUMPER_DESKTOP_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/Source/Apps/Desktop/*.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Apps/Desktop/*.hpp"
)

file(GLOB_RECURSE UEDUMPER_UI_FILES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/Resources/UI/*"
    "${CMAKE_SOURCE_DIR}/Examples/Lua/*"
    "${CMAKE_SOURCE_DIR}/Examples/Decryption/*"
)

set(UEDUMPER_UI_SOURCE "${CMAKE_BINARY_DIR}/Generated/UiFiles.cpp")

add_custom_command(
    OUTPUT "${UEDUMPER_UI_SOURCE}"
    COMMAND ${CMAKE_COMMAND}
        "-DEMBED_ROOT=${CMAKE_SOURCE_DIR}/Resources/UI|${CMAKE_SOURCE_DIR}/Examples/Lua|Decryption=${CMAKE_SOURCE_DIR}/Examples/Decryption"
        -DEMBED_OUTPUT=${UEDUMPER_UI_SOURCE}
        -DEMBED_HEADER=Apps/Desktop/UiFiles.hpp
        -DEMBED_NAMESPACE=UiFiles
        -P "${CMAKE_SOURCE_DIR}/CMake/EmbedFiles.cmake"
    DEPENDS ${UEDUMPER_UI_FILES} "${CMAKE_SOURCE_DIR}/CMake/EmbedFiles.cmake"
    COMMENT "Embedding the interface files"
    VERBATIM
)

add_executable(UEDumper ${UEDUMPER_DESKTOP_SOURCES} "${UEDUMPER_UI_SOURCE}")

source_group(TREE "${CMAKE_SOURCE_DIR}/Source" PREFIX "Source" FILES ${UEDUMPER_DESKTOP_SOURCES})

target_link_libraries(UEDumper PRIVATE
    uedumper_core
    uedumper_script
    uedumper_mcp
    uedumper_rmlui
    uedumper_json
    uedumper_toml
    uedumper_stb
)

if (WIN32)
    target_sources(UEDumper PRIVATE "${CMAKE_SOURCE_DIR}/Resources/Windows/UEDumper.rc")
    set_target_properties(UEDumper PROPERTIES WIN32_EXECUTABLE $<NOT:$<CONFIG:Debug>>)
endif ()

if (MINGW)
    target_link_options(UEDumper PRIVATE -static)
endif ()

file(GLOB_RECURSE UEDUMPER_CLI_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/Source/Apps/Cli/*.cpp"
    "${CMAKE_SOURCE_DIR}/Source/Apps/Cli/*.hpp"
)

add_executable(UEDumperCLI ${UEDUMPER_CLI_SOURCES})

source_group(TREE "${CMAKE_SOURCE_DIR}/Source" PREFIX "Source" FILES ${UEDUMPER_CLI_SOURCES})

target_link_libraries(UEDumperCLI PRIVATE uedumper_core uedumper_script uedumper_mcp)

if (MINGW)
    target_link_options(UEDumperCLI PRIVATE -static)
endif ()

set(UEDUMPER_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/Output/${CMAKE_SYSTEM_NAME}/$<CONFIG>")

set_target_properties(UEDumper UEDumperCLI PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${UEDUMPER_OUTPUT_DIRECTORY}"
    VS_DEBUGGER_WORKING_DIRECTORY "${UEDUMPER_OUTPUT_DIRECTORY}"
)

set_property(DIRECTORY "${CMAKE_SOURCE_DIR}" PROPERTY VS_STARTUP_PROJECT UEDumper)

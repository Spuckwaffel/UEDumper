include(FetchContent)

add_library(uedumper_json INTERFACE)
target_include_directories(uedumper_json SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")

add_library(uedumper_stb INTERFACE)
target_include_directories(uedumper_stb SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")

add_library(uedumper_aes STATIC AES/AES.cpp)
target_include_directories(uedumper_aes SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

add_library(uedumper_toml INTERFACE)
target_include_directories(uedumper_toml SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(uedumper_toml INTERFACE TOML_EXCEPTIONS=0)

file(GLOB UEDUMPER_LUA_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Lua/*.c")

add_library(uedumper_lua STATIC ${UEDUMPER_LUA_SOURCES})
target_include_directories(uedumper_lua SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/Lua")

if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_compile_definitions(uedumper_lua PRIVATE LUA_USE_LINUX)
    target_link_libraries(uedumper_lua PRIVATE ${CMAKE_DL_LIBS} m)
endif ()

add_library(uedumper_sol INTERFACE)
target_include_directories(uedumper_sol SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(uedumper_sol INTERFACE SOL_ALL_SAFETIES_ON=1)
target_link_libraries(uedumper_sol INTERFACE uedumper_lua)

add_library(uedumper_httplib INTERFACE)
target_include_directories(uedumper_httplib SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")

if (WIN32)
    target_compile_definitions(uedumper_httplib INTERFACE _WIN32_WINNT=0x0A00)
    target_link_libraries(uedumper_httplib INTERFACE ws2_32)
endif ()

if (NOT WIN32 AND NOT UEDUMPER_FETCH_DEPENDENCIES)
    find_package(SDL3 CONFIG QUIET)
    find_package(Freetype QUIET)
    find_package(ZLIB QUIET GLOBAL)
endif ()

add_library(uedumper_zlib INTERFACE)

if (ZLIB_FOUND)
    target_link_libraries(uedumper_zlib INTERFACE ZLIB::ZLIB)
else ()
    set(ZLIB_BUILD_SHARED OFF CACHE BOOL "" FORCE)
    set(ZLIB_BUILD_STATIC ON CACHE BOOL "" FORCE)
    set(ZLIB_BUILD_TESTING OFF CACHE BOOL "" FORCE)
    set(ZLIB_INSTALL OFF CACHE BOOL "" FORCE)

    FetchContent_Declare(zlib
        URL "https://github.com/madler/zlib/releases/download/v${UEDUMPER_ZLIB_VERSION}/zlib-${UEDUMPER_ZLIB_VERSION}.tar.gz"
        URL_HASH SHA256=${UEDUMPER_ZLIB_SHA256}
        EXCLUDE_FROM_ALL
    )

    FetchContent_MakeAvailable(zlib)

    target_link_libraries(uedumper_zlib INTERFACE ZLIB::ZLIBSTATIC)
endif ()

if (NOT SDL3_FOUND)
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)

    FetchContent_Declare(SDL3
        URL "https://github.com/libsdl-org/SDL/releases/download/release-${UEDUMPER_SDL3_VERSION}/SDL3-${UEDUMPER_SDL3_VERSION}.tar.gz"
    )

    FetchContent_MakeAvailable(SDL3)
endif ()

if (NOT FREETYPE_FOUND)
    set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
    set(SKIP_INSTALL_ALL ON CACHE BOOL "" FORCE)

    FetchContent_Declare(freetype
        URL "https://github.com/freetype/freetype/archive/refs/tags/VER-${UEDUMPER_FREETYPE_VERSION}.tar.gz"
    )

    FetchContent_MakeAvailable(freetype)

    add_library(Freetype::Freetype ALIAS freetype)
endif ()

file(GLOB_RECURSE UEDUMPER_RMLUI_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/RmlUi/Source/Core/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/RmlUi/Source/Debugger/*.cpp"
)

add_library(uedumper_rmlui STATIC
    ${UEDUMPER_RMLUI_SOURCES}
    RmlUi/Backends/RmlUi_Platform_SDL.cpp
    RmlUi/Backends/RmlUi_Renderer_GL3.cpp
)

target_include_directories(uedumper_rmlui SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/RmlUi/Include"
    "${CMAKE_CURRENT_SOURCE_DIR}/RmlUi/Backends"
)

target_compile_features(uedumper_rmlui PUBLIC cxx_std_17)
target_compile_definitions(uedumper_rmlui PUBLIC RMLUI_STATIC_LIB RMLUI_SDL_VERSION_MAJOR=3)
target_compile_definitions(uedumper_rmlui PRIVATE RMLUI_FONT_ENGINE_FREETYPE "RMLUI_VERSION=\"6.3\"")
target_link_libraries(uedumper_rmlui PUBLIC SDL3::SDL3 PRIVATE Freetype::Freetype ${CMAKE_DL_LIBS})

if (MSVC)
    target_compile_options(uedumper_rmlui PRIVATE /utf-8 /MP)
endif ()

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(uedumper_rmlui PRIVATE $<$<CONFIG:Debug>:-O2>)
endif ()

if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(uedumper_rmlui PRIVATE -Wno-stringop-overflow)
endif ()

set(CAPSTONE_ARCHITECTURE_DEFAULT OFF CACHE BOOL "" FORCE)
set(CAPSTONE_X86_SUPPORT ON CACHE BOOL "" FORCE)
set(CAPSTONE_ARM64_SUPPORT ON CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_CSTOOL OFF CACHE BOOL "" FORCE)
set(CAPSTONE_INSTALL OFF CACHE BOOL "" FORCE)

FetchContent_Declare(capstone
    URL "https://github.com/capstone-engine/capstone/archive/refs/tags/${UEDUMPER_CAPSTONE_VERSION}.tar.gz"
    EXCLUDE_FROM_ALL
)

FetchContent_MakeAvailable(capstone)

add_library(uedumper_capstone INTERFACE)
target_include_directories(uedumper_capstone SYSTEM INTERFACE "${capstone_SOURCE_DIR}/include")
target_link_libraries(uedumper_capstone INTERFACE capstone_static)

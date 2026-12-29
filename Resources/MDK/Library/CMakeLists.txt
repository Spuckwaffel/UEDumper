add_library(mdk STATIC
    Source/MDK.cpp
    Source/Memory.cpp
    Source/MemoryLinux.cpp
    Source/MemoryWindows.cpp
)

target_include_directories(mdk PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/Include")
target_compile_features(mdk PUBLIC cxx_std_23)

if (WIN32)
    target_compile_definitions(mdk PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
endif ()

if (MSVC)
    target_compile_options(mdk PUBLIC /utf-8 /permissive- /Zc:__cplusplus /bigobj)
else ()
    target_compile_options(mdk PRIVATE -Wall -Wextra)
endif ()

if (MINGW)
    target_compile_options(mdk PUBLIC -Wa,-mbig-obj)
    target_link_options(mdk INTERFACE -static)
endif ()

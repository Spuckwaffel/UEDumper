add_executable(MDKTest Main.cpp)

target_include_directories(MDKTest PRIVATE "${MDK_GENERATED_DIRECTORY}" "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(MDKTest PRIVATE mdk)

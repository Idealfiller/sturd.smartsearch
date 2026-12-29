cmake_minimum_required(VERSION 3.20)
project(winshun_quicksearch LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Static CRT on MSVC so quicksearch.exe has zero external VCRUNTIME DLL dependencies
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# Core library (cross-platform testable, zero dependency on winshun.h)
add_library(quicksearch_core STATIC
    src/url_utils.cpp
    src/engines.cpp
    src/mouse_hook.cpp
)
target_include_directories(quicksearch_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(MSVC)
    target_compile_options(quicksearch_core PRIVATE /utf-8 /W4)
else()
    target_compile_options(quicksearch_core PRIVATE -Wall -Wextra)
endif()

# Main WinShun plugin executable (requires winshun.h from WinShun SDK in sdk/ or plugin root)
set(WINSHUN_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/sdk" CACHE PATH "Directory containing winshun.h")
if(EXISTS "${WINSHUN_SDK_DIR}/winshun.h" OR EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/winshun.h")
    add_executable(quicksearch src/main.cpp)
    target_link_libraries(quicksearch PRIVATE quicksearch_core)
    target_include_directories(quicksearch PRIVATE
        "${WINSHUN_SDK_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}"
    )
    if(WIN32)
        target_link_libraries(quicksearch PRIVATE user32 kernel32)
    endif()
    if(MSVC)
        target_compile_options(quicksearch PRIVATE /utf-8 /W4 /O2)
    endif()
    # Copy built quicksearch.exe directly into plugin root for immediate `ws plugin install`
    add_custom_command(TARGET quicksearch POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:quicksearch>
            "${CMAKE_CURRENT_SOURCE_DIR}/quicksearch.exe"
    )
else()
    message(STATUS "winshun.h not found yet: copy WinShun's src/plugins-sdk/winshun.h into sdk/ or project root to build quicksearch.exe")
endif()

# Unit tests for URL detection, EngineStore persistence, and WH_MOUSE_LL state machine
enable_testing()
add_executable(quicksearch_tests tests/test_core.cpp)
target_link_libraries(quicksearch_tests PRIVATE quicksearch_core)
if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(quicksearch_tests PRIVATE Threads::Threads)
endif()
add_test(NAME quicksearch_tests COMMAND quicksearch_tests)

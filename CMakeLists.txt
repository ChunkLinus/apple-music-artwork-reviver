cmake_minimum_required(VERSION 3.16)
project(am_artwork_reviver C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT WIN32)
    message(FATAL_ERROR "Apple Music Artwork Reviver targets Windows 10/11 (uses winsqlite3.dll, WinHTTP, and Winsock2).")
endif()

set(CORE_SOURCES
    src/sqlite_shim.c
    src/platform_win.c
    src/db.c
    src/inflate.c
    src/fetcher.c
    src/musicdb.c
    src/diagnostics.c
)

add_library(am_core STATIC ${CORE_SOURCES})
target_include_directories(am_core PUBLIC src)
target_link_libraries(am_core PUBLIC ws2_32 winhttp shell32 user32 ole32 bcrypt)

if(MINGW)
    target_compile_options(am_core PRIVATE -Wall -Wextra -Wpedantic -Werror -finput-charset=UTF-8 -fexec-charset=UTF-8 -municode)
    target_link_options(am_core PUBLIC -municode)
elseif(MSVC)
    target_compile_options(am_core PRIVATE /W4 /WX /utf-8)
    target_compile_definitions(am_core PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

add_executable(am-artwork-reviver src/main.c)
target_link_libraries(am-artwork-reviver PRIVATE am_core)
if(MINGW)
    target_compile_options(am-artwork-reviver PRIVATE -Wall -Wextra -Wpedantic -Werror -finput-charset=UTF-8 -fexec-charset=UTF-8 -municode)
    target_link_options(am-artwork-reviver PRIVATE -static -s -municode)
elseif(MSVC)
    target_compile_options(am-artwork-reviver PRIVATE /W4 /WX /utf-8)
    target_compile_definitions(am-artwork-reviver PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

enable_testing()
add_executable(test_am_artwork_reviver tests/test_main.c)
target_link_libraries(test_am_artwork_reviver PRIVATE am_core)
if(MINGW)
    target_compile_options(test_am_artwork_reviver PRIVATE -Wall -Wextra -Wpedantic -Werror -finput-charset=UTF-8 -fexec-charset=UTF-8 -municode)
    target_link_options(test_am_artwork_reviver PRIVATE -static -municode)
elseif(MSVC)
    target_compile_options(test_am_artwork_reviver PRIVATE /W4 /WX /utf-8)
    target_compile_definitions(test_am_artwork_reviver PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME unit_tests COMMAND test_am_artwork_reviver $<TARGET_FILE:am-artwork-reviver>)

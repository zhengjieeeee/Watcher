cmake_minimum_required(VERSION 3.16)
project(Watcher LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/bin)

add_executable(watcher
    main.cpp
    MemoryWatcher.hpp
    LinkWatcher.hpp
    DebugWatcher.hpp
    printer.hpp
)

target_link_libraries(watcher PRIVATE
    iphlpapi
    psapi
    ws2_32
    dbghelp
)

# 静态链接 MinGW 运行时, 迁移到其他电脑无需附带额外 DLL
if(MINGW)
    target_link_options(watcher PRIVATE
        -static-libgcc
        -static-libstdc++
        -static
    )
endif()

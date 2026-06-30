cmake_minimum_required(VERSION 3.15)
project(mdntp CXX)

# C++17 标准
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 构建类型
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# MSVC 编译选项
if(MSVC)
    add_compile_options(/W4 /WX- /permissive-)
    add_compile_options($<$<CONFIG:Release>:/O2>)
    add_compile_options($<$<CONFIG:Debug>:/Zi>)
    # 安全检查
    add_compile_options(/sdl)
    # UTF-8 源码
    add_compile_options(/utf-8)
endif()

# 包含目录
include_directories(${CMAKE_SOURCE_DIR}/include)

# NTP 客户端静态库
add_library(mdntp_ntp STATIC
    src/ntp_client.cpp
)

target_include_directories(mdntp_ntp PUBLIC
    ${CMAKE_SOURCE_DIR}/include
)

# 链接 Winsock
target_link_libraries(mdntp_ntp PUBLIC ws2_32)

# 时钟调整模块静态库
add_library(mdntp_clock STATIC
    src/clock_adjuster.cpp
)

target_include_directories(mdntp_clock PUBLIC
    ${CMAKE_SOURCE_DIR}/include
)

# 链接 Windows API
target_link_libraries(mdntp_clock PUBLIC mdntp_ntp)

# 源管理模块静态库
add_library(mdntp_source_manager STATIC
    src/source_manager.cpp
)

target_include_directories(mdntp_source_manager PUBLIC
    ${CMAKE_SOURCE_DIR}/include
)

# 链接依赖库
target_link_libraries(mdntp_source_manager PUBLIC mdntp_ntp)

# NTP 客户端单元测试可执行文件
add_executable(test_ntp_client
    tests/test_ntp_client.cpp
)

target_link_libraries(test_ntp_client PRIVATE mdntp_ntp)

# 时钟调整模块单元测试可执行文件
add_executable(test_clock_adjuster
    tests/test_clock_adjuster.cpp
)

target_link_libraries(test_clock_adjuster PRIVATE mdntp_clock)

# 源管理模块单元测试可执行文件
add_executable(test_source_manager
    tests/test_source_manager.cpp
)

target_link_libraries(test_source_manager PRIVATE mdntp_source_manager)

# 设置输出目录
set_target_properties(mdntp_ntp PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)

set_target_properties(mdntp_clock PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)

set_target_properties(mdntp_source_manager PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)

set_target_properties(test_ntp_client PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)

set_target_properties(test_clock_adjuster PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)

set_target_properties(test_source_manager PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)

# 精度测试可执行文件
add_executable(precision_test
    tests/precision_test.cpp
)

target_link_libraries(precision_test PRIVATE
    mdntp_ntp
    mdntp_clock
    mdntp_source_manager
)

# 集成测试可执行文件
add_executable(integration_test
    tests/integration_test.cpp
)

target_link_libraries(integration_test PRIVATE
    mdntp_ntp
    mdntp_clock
    mdntp_source_manager
)

set_target_properties(precision_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)

set_target_properties(integration_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
)

# 启用测试
enable_testing()
add_test(NAME test_ntp_client COMMAND test_ntp_client)
add_test(NAME test_clock_adjuster COMMAND test_clock_adjuster)
add_test(NAME test_source_manager COMMAND test_source_manager)
add_test(NAME precision_test COMMAND precision_test --measure)
add_test(NAME integration_test COMMAND integration_test --rounds=2)

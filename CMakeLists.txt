# Cmake最低版本
cmake_minimum_required(VERSION 3.16)

# 定义下面使用语言
project(ecu_gateway LANGUAGES CXX)

# 配置 C++17 标准
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF) # 禁用编译器特有的 C++ 语言扩展

# 查找第三方 JSON 库
find_package(nlohmann_json REQUIRED) # 第三方JSON库

# 添加可执行目标
add_executable(gateway apps/gateway/main.cpp) # 编译正常 Gateway
add_executable(gateway_send_failure_test apps/gateway/main.cpp) # 编译专门用于测试的 Gateway
# 编译 gateway_send_failure_test 时，定义宏 GATEWAY_TEST_FAIL_CLUSTER_ONCE,用于测试
target_compile_definitions(gateway_send_failure_test PRIVATE GATEWAY_TEST_FAIL_CLUSTER_ONCE)
add_executable(power_ecu apps/power_ecu/main.cpp)
add_executable(cluster_ecu apps/cluster_ecu/main.cpp)

# 创建静态库
add_library(protocol STATIC src/protocol/TcpFrameCodec.cpp src/protocol/TcpFrameDecoder.cpp)
# 设置头文件搜索路径
target_include_directories(protocol PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
# 设置库依赖关系
target_link_libraries(gateway PRIVATE protocol)
target_link_libraries(gateway_send_failure_test PRIVATE protocol)
target_link_libraries(power_ecu PRIVATE protocol)
target_link_libraries(cluster_ecu PRIVATE protocol)

add_library(message_json_codec STATIC src/message/MessageJsonCodec.cpp)
target_include_directories(message_json_codec PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(message_json_codec PRIVATE nlohmann_json::nlohmann_json)
target_link_libraries(gateway PRIVATE message_json_codec)
target_link_libraries(gateway_send_failure_test PRIVATE message_json_codec)
target_link_libraries(power_ecu PRIVATE message_json_codec)
target_link_libraries(cluster_ecu PRIVATE message_json_codec)

add_library(connection_manager STATIC src/gateway/ConnectionManager.cpp)
target_include_directories(connection_manager PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(gateway PRIVATE connection_manager)
target_link_libraries(gateway_send_failure_test PRIVATE connection_manager)

add_library(device_manager STATIC src/gateway/DeviceManager.cpp)
target_include_directories(device_manager PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(gateway PRIVATE device_manager)
target_link_libraries(gateway_send_failure_test PRIVATE device_manager)

add_executable(device_manager_test tests/device_manager_test.cpp)
target_link_libraries(device_manager_test PRIVATE device_manager)

add_library(tcp_sender STATIC src/gateway/TcpSender.cpp)
target_include_directories(tcp_sender PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(tcp_sender PUBLIC connection_manager)
target_link_libraries(gateway PRIVATE tcp_sender)
target_link_libraries(gateway_send_failure_test PRIVATE tcp_sender)

add_executable(tcp_sender_test tests/tcp_sender_test.cpp)
target_link_libraries(tcp_sender_test PRIVATE tcp_sender protocol)

add_executable(tcp_frame_codec_test tests/tcp_frame_codec_test.cpp)
target_link_libraries(tcp_frame_codec_test PRIVATE protocol)

add_executable(tcp_frame_decoder_test tests/tcp_frame_decoder_test.cpp)
target_link_libraries(tcp_frame_decoder_test PRIVATE protocol)

add_executable(message_json_codec_test tests/message_json_codec_test.cpp)
target_link_libraries(message_json_codec_test PRIVATE message_json_codec nlohmann_json::nlohmann_json)

add_executable(connection_manager_test tests/connection_manager_test.cpp)
target_link_libraries(connection_manager_test PRIVATE connection_manager)

# UART 编解码独立构建，供 UART 单元测试链接。
add_library(uart_protocol STATIC src/protocol/UartFrameCodec.cpp src/protocol/UartFrameDecoder.cpp)
target_include_directories(uart_protocol PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

add_executable(uart_frame_codec_test tests/uart_frame_codec_test.cpp)
target_link_libraries(uart_frame_codec_test PRIVATE uart_protocol)

add_library(uart_port STATIC src/gateway/UartPort.cpp)
target_link_libraries(uart_port PUBLIC uart_protocol)
target_link_libraries(gateway PRIVATE uart_port)
target_link_libraries(gateway_send_failure_test PRIVATE uart_port)

add_executable(uart_port_pty_test tests/uart_port_pty_test.cpp)
target_link_libraries(uart_port_pty_test PRIVATE uart_port)
target_link_options(uart_port_pty_test PRIVATE "LINKER:--wrap=write")

enable_testing()
add_test(NAME uart_port_pty COMMAND uart_port_pty_test)
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME gateway_uart_pty
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/gateway_uart_pty_test.py
                     $<TARGET_FILE:gateway>)
    add_test(NAME gateway_uart_reconnect
             COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/gateway_uart_reconnect_test.py
                     $<TARGET_FILE:gateway>)
    set_tests_properties(gateway_uart_pty gateway_uart_reconnect PROPERTIES RUN_SERIAL TRUE)
endif()

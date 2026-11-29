cmake_minimum_required(VERSION 3.20)

project(powerlog)

set(CMAKE_CXX_STANDARD 20)
find_package(Curses REQUIRED)
find_package(Threads REQUIRED)
option(POWERLOG_WITH_MQTT "Build MQTT publisher" ON)

add_executable(powerlog
    src/main.cpp
    src/p1_logger.cpp
    src/freenove_lcd.cpp
    src/terminal_display.cpp
)

target_include_directories(powerlog PRIVATE ${CURSES_INCLUDE_DIRS})
target_link_libraries(powerlog PRIVATE ${CURSES_LIBRARIES} Threads::Threads)
if(POWERLOG_WITH_MQTT)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(MOSQUITTO REQUIRED IMPORTED_TARGET libmosquitto)
    target_sources(powerlog PRIVATE src/mqtt_grid_publisher.cpp)
    target_compile_definitions(powerlog PRIVATE POWERLOG_WITH_MQTT)
    target_link_libraries(powerlog PRIVATE PkgConfig::MOSQUITTO)
endif()

configure_file(plot_powerlog.py plot_powerlog.py COPYONLY)

include(CTest)
if(BUILD_TESTING AND POWERLOG_WITH_MQTT)
    add_executable(powerlog_grid_tests
        tests/grid_tests.cpp
        src/p1_logger.cpp
        src/mqtt_grid_publisher.cpp
    )
    target_include_directories(powerlog_grid_tests PRIVATE src)
    target_link_libraries(powerlog_grid_tests PRIVATE Threads::Threads PkgConfig::MOSQUITTO util)
    add_test(NAME powerlog_grid_tests COMMAND powerlog_grid_tests)
    find_program(MOSQUITTO_BROKER mosquitto)
    find_program(MOSQUITTO_PASSWD mosquitto_passwd)
    if(MOSQUITTO_BROKER AND MOSQUITTO_PASSWD)
        add_executable(powerlog_mqtt_tests tests/mqtt_tests.cpp src/mqtt_grid_publisher.cpp src/p1_logger.cpp)
        target_include_directories(powerlog_mqtt_tests PRIVATE src)
        target_link_libraries(powerlog_mqtt_tests PRIVATE Threads::Threads PkgConfig::MOSQUITTO util)
        add_test(NAME powerlog_mqtt_qos0 COMMAND powerlog_mqtt_tests "${MOSQUITTO_BROKER}" "${MOSQUITTO_PASSWD}" 0)
        add_test(NAME powerlog_mqtt_qos1 COMMAND powerlog_mqtt_tests "${MOSQUITTO_BROKER}" "${MOSQUITTO_PASSWD}" 1)
        add_test(NAME powerlog_mqtt_qos2 COMMAND powerlog_mqtt_tests "${MOSQUITTO_BROKER}" "${MOSQUITTO_PASSWD}" 2)
        set_tests_properties(powerlog_mqtt_qos0 powerlog_mqtt_qos1 powerlog_mqtt_qos2 PROPERTIES TIMEOUT 40)
    endif()
endif()

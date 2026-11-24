cmake_minimum_required(VERSION 3.10)
project(serial_mux C)

set(CMAKE_C_STANDARD 11)

option(INSTALL_SYSTEMD_SERVICE "Install systemd template service and launcher" OFF)
option(INSTALL_INI_TO_SYSCONFDIR "Install serial_mux.ini to sysconfdir instead of bindir" OFF)

add_executable(serial_mux serial_mux.c)
add_executable(serial_mux_client serial_mux_client.c)

install(TARGETS serial_mux serial_mux_client DESTINATION bin)
install(PROGRAMS serial_terminals.sh test_serial_mux.sh DESTINATION bin)

if(INSTALL_INI_TO_SYSCONFDIR)
    install(FILES serial_mux.ini DESTINATION ${CMAKE_INSTALL_SYSCONFDIR})
else()
    install(FILES serial_mux.ini dut.ini DESTINATION etc)
endif()

if(INSTALL_SYSTEMD_SERVICE)
    install(PROGRAMS serial_mux_run.sh DESTINATION bin)
    install(FILES serial_mux@.service DESTINATION lib/systemd/system)
endif()

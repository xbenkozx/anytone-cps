# Headless tests, not part of the default build:
#   cmake -B build -DANYTONE_BUILD_TESTS=ON && cmake --build build --target list-order-test
#   build/tests/list-order-test <codeplug.atd> [...]
find_package(Qt6 REQUIRED COMPONENTS Core SerialPort)

qt_add_executable(list-order-test
    list_order_test.cpp
    ${CMAKE_SOURCE_DIR}/desktop/src/device.cpp
    ${CMAKE_SOURCE_DIR}/desktop/include/device.h
)
set_target_properties(list-order-test PROPERTIES
    CXX_STANDARD 20
    AUTOMOC ON
)
target_include_directories(list-order-test PRIVATE ${CMAKE_SOURCE_DIR}/desktop/include)
target_link_libraries(list-order-test PRIVATE Qt6::Core Qt6::SerialPort anytone-lib)

# Read-only radio probe (sends PROGRAM, read and END only):
#   build/tests/serial-peek /dev/ttyACM0 4840000
qt_add_executable(serial-peek serial_peek.cpp
    ${CMAKE_SOURCE_DIR}/desktop/src/device.cpp
    ${CMAKE_SOURCE_DIR}/desktop/include/device.h
)
set_target_properties(serial-peek PROPERTIES CXX_STANDARD 20 AUTOMOC ON)
target_include_directories(serial-peek PRIVATE ${CMAKE_SOURCE_DIR}/desktop/include)
target_link_libraries(serial-peek PRIVATE Qt6::Core Qt6::SerialPort anytone-lib)

# Contact database restore / check (dry = in-memory, write|verify = radio):
qt_add_executable(contacts-tool contacts_tool.cpp
    ${CMAKE_SOURCE_DIR}/desktop/src/device.cpp
    ${CMAKE_SOURCE_DIR}/desktop/include/device.h
)
set_target_properties(contacts-tool PROPERTIES CXX_STANDARD 20 AUTOMOC ON)
target_include_directories(contacts-tool PRIVATE ${CMAKE_SOURCE_DIR}/desktop/include)
target_link_libraries(contacts-tool PRIVATE Qt6::Core Qt6::SerialPort anytone-lib)

# CSV import and the Quick Text layout, headless (no radio):
#   cmake --build build --target csv-import-test && ctest --test-dir build/tests --output-on-failure
enable_testing()
qt_add_executable(csv-import-test csv_import_test.cpp
    ${CMAKE_SOURCE_DIR}/desktop/src/csv.cpp
    ${CMAKE_SOURCE_DIR}/desktop/include/csv.h
    ${CMAKE_SOURCE_DIR}/desktop/src/device.cpp
    ${CMAKE_SOURCE_DIR}/desktop/include/device.h
)
set_target_properties(csv-import-test PROPERTIES CXX_STANDARD 20 AUTOMOC ON)
target_include_directories(csv-import-test PRIVATE ${CMAKE_SOURCE_DIR}/desktop/include)
target_link_libraries(csv-import-test PRIVATE Qt6::Core Qt6::SerialPort anytone-lib)
add_test(NAME csv-import-test COMMAND csv-import-test)

# Every setting must survive saving to .atd and loading again:
qt_add_executable(xml-roundtrip-test xml_roundtrip_test.cpp
    ${CMAKE_SOURCE_DIR}/desktop/src/device.cpp
    ${CMAKE_SOURCE_DIR}/desktop/include/device.h
)
set_target_properties(xml-roundtrip-test PROPERTIES CXX_STANDARD 20 AUTOMOC ON)
target_include_directories(xml-roundtrip-test PRIVATE ${CMAKE_SOURCE_DIR}/desktop/include)
target_link_libraries(xml-roundtrip-test PRIVATE Qt6::Core Qt6::SerialPort anytone-lib)

# Round trip of every anytone-cli file flag and setting, plus the safety refusals (needs -DANYTONE_BUILD_CLI=ON and bash):
#   cmake --build build && ctest --test-dir build -R cli_roundtrip --output-on-failure
find_program(ANYTONE_BASH bash)
if(ANYTONE_BUILD_CLI AND ANYTONE_BASH)
  add_test(NAME cli_roundtrip COMMAND ${ANYTONE_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/cli_roundtrip/run.sh $<TARGET_FILE:anytone-cli>)
endif()

# Firmware update against a simulated bootloader, in memory and through a pseudo-terminal (no radio):
#   cmake --build build --target firmware-update-test && ctest --test-dir build/tests --output-on-failure -R firmware-update
#   build/tests/firmware-update-test package <vendor package>.spi      a vendor package through the exchange into a simulated flash
qt_add_executable(firmware-update-test firmware_update_test.cpp)
set_target_properties(firmware-update-test PROPERTIES CXX_STANDARD 20 AUTOMOC ON)
target_link_libraries(firmware-update-test PRIVATE Qt6::Core Qt6::SerialPort anytone-lib)
if(UNIX AND NOT APPLE)
  target_link_libraries(firmware-update-test PRIVATE util)
endif()
add_test(NAME firmware-update-test COMMAND firmware-update-test)

# The firmware commands of anytone-cli against a simulated radio on a pseudo-terminal (needs -DANYTONE_BUILD_CLI=ON and bash):
#   cmake --build build && ctest --test-dir build -R firmware_cli --output-on-failure
if(ANYTONE_BUILD_CLI AND ANYTONE_BASH AND UNIX)
  add_test(NAME firmware_cli COMMAND ${ANYTONE_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/firmware_cli/run.sh $<TARGET_FILE:anytone-cli> $<TARGET_FILE:firmware-update-test>)
endif()

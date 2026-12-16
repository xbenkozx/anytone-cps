# cmake -B build -DANYTONE_BUILD_CLI=ON && cmake --build build --target anytone-cli
find_package(Qt6 REQUIRED COMPONENTS Core SerialPort)
qt_add_executable(anytone-cli anytone_cli.cpp
    ${CMAKE_SOURCE_DIR}/desktop/src/device.cpp
    ${CMAKE_SOURCE_DIR}/desktop/src/csv.cpp
    build_inputs.cpp settings_patch.cpp codeplug_snapshot.cpp firmware_command.cpp
    ${CMAKE_SOURCE_DIR}/desktop/include/device.h
    ${CMAKE_SOURCE_DIR}/desktop/include/csv.h
)
set_target_properties(anytone-cli PROPERTIES CXX_STANDARD 20 AUTOMOC ON)
target_include_directories(anytone-cli PRIVATE ${CMAKE_SOURCE_DIR}/desktop/include ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(anytone-cli PRIVATE Qt6::Core Qt6::SerialPort anytone-lib)

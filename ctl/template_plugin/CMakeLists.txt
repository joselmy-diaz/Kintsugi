# {{name}}: a plugin for Kintsugi, built with its SDK.
# With a Kintsugi that is not installed: cmake -B build -DKintsugi_DIR=/path/to/Kintsugi/out/build/release
cmake_minimum_required(VERSION 3.14)
project({{name}} C)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Kintsugi CONFIG REQUIRED)

kintsugi_add_plugin({{name}} src/{{name}}.c)
target_compile_options({{name}} PRIVATE -Wall -Wextra)

enable_testing()
add_test(NAME {{name}} COMMAND ${Kintsugi_CTL} test ${CMAKE_SOURCE_DIR}/tests)
set_tests_properties({{name}} PROPERTIES ENVIRONMENT "KINTSUGI_PLUGIN_PATH=${CMAKE_BINARY_DIR}/plugins")

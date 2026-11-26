cmake_minimum_required(VERSION 3.20)
project(guile_cpp VERSION 1.8.8 LANGUAGES CXX)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
endif()

# Find GMP
find_path(GMP_INCLUDE_DIR gmp.h
    HINTS /opt/homebrew/include /usr/local/include /usr/include)
find_library(GMP_LIBRARY gmp
    HINTS /opt/homebrew/lib /usr/local/lib /usr/lib)

if(NOT GMP_INCLUDE_DIR OR NOT GMP_LIBRARY)
    message(FATAL_ERROR "GMP library not found")
endif()

set(GUILE_CPP_SOURCES
    src/gc.cpp
    src/error.cpp
    src/symbols.cpp
    src/eq.cpp
    src/list.cpp
    src/vectors.cpp
    src/chars.cpp
    src/strings.cpp
    src/srfi13_14.cpp
    src/numbers.cpp
    src/hashtab.cpp
    src/properties.cpp
    src/ports.cpp
    src/read.cpp
    src/print.cpp
    src/struct.cpp
    src/fluids.cpp
    src/modules.cpp
    src/eval.cpp
    src/bytecode.cpp
    src/jit_arm64.cpp
    src/load.cpp
    src/options.cpp
    src/posix.cpp
    src/stime.cpp
    src/regex.cpp
    src/socket.cpp
    src/arrays.cpp
    src/sort.cpp
    src/random.cpp
    src/srfi1_60.cpp
    src/goops.cpp
    src/environments.cpp
    src/misc.cpp
    src/vm.cpp
)

add_library(guile_cpp STATIC ${GUILE_CPP_SOURCES})
set_target_properties(guile_cpp PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)
target_compile_options(guile_cpp PRIVATE
    -O3
    -Wall -Wextra
    -Wno-unused-parameter
    -Wno-missing-field-initializers
)
target_include_directories(guile_cpp PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${GMP_INCLUDE_DIR}
)
target_link_libraries(guile_cpp PUBLIC ${GMP_LIBRARY} pthread)
target_compile_definitions(guile_cpp PUBLIC
    GUILE_CPP_PKGDATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/share/guile"
    GUILE_CPP_LIBRARY_DIR="${CMAKE_CURRENT_SOURCE_DIR}/share/guile/1.8"
    GUILE_CPP_SITE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/share/guile/site"
    GUILE_CPP_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    add_executable(guile src/main.cpp)
    target_link_libraries(guile PRIVATE guile_cpp)

    add_executable(guile_cpp_tests tests/cpp_tests.cpp)
    target_link_libraries(guile_cpp_tests PRIVATE guile_cpp)
endif()

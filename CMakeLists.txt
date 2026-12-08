cmake_minimum_required(VERSION 3.20)
project(guile_cpp VERSION 0.1.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(GUILE_CPP_IS_TOP_LEVEL OFF)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(GUILE_CPP_IS_TOP_LEVEL ON)
    if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
        set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
    endif()
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
endif()

option(GUILE_CPP_BUILD_TESTS "Build guile_cpp C++ unit tests" ${GUILE_CPP_IS_TOP_LEVEL})
option(GUILE_CPP_BUILD_EXAMPLES "Build guile_cpp embedding examples" ${GUILE_CPP_IS_TOP_LEVEL})

find_package(Threads REQUIRED)

set(GUILE_CPP_SOURCES
    src/gc.cpp
    src/gc_alloc.cpp
    src/gc_minor.cpp
    src/error.cpp
    src/symbols.cpp
    src/eq.cpp
    src/list.cpp
    src/vectors.cpp
    src/chars.cpp
    src/strings.cpp
    src/srfi14.cpp
    src/srfi13.cpp
    src/ho_prims.cpp
    src/bigint_core.cpp
    src/bigint_fft.cpp
    src/bigint_mul_div.cpp
    src/bigint_nt.cpp
    src/bigint_conv.cpp
    src/numbers.cpp
    src/numbers_trans.cpp
    src/numbers_parse.cpp
    src/hashtab.cpp
    src/properties.cpp
    src/ports.cpp
    src/read.cpp
    src/print.cpp
    src/struct.cpp
    src/fluids.cpp
    src/modules.cpp
    src/eval.cpp
    src/eval_macros.cpp
    src/bytecode/bc_escape.cpp
    src/bytecode/bc_comp_scope.cpp
    src/bytecode/bc_comp_forms.cpp
    src/bytecode/bc_comp_builtins.cpp
    src/bytecode/bc_compiler.cpp
    src/bytecode/bc_helpers.cpp
    src/bytecode/bc_vm_loop.cpp
    src/bytecode/bc_runtime.cpp
    src/jit/jit_cluster.cpp
    src/jit/jit_analysis.cpp
    src/jit/jit_ir_build.cpp
    src/jit/jit_ir_types.cpp
    src/jit/jit_ir_licm.cpp
    src/jit/jit_ir_opt.cpp
    src/jit/jit_ir_verify.cpp
    src/jit/jit_arm64_tramps.cpp
    src/jit/jit_arm64_frame.cpp
    src/jit/jit_arm64_ops_core.cpp
    src/jit/jit_arm64_ops_data.cpp
    src/jit/jit_arm64_emit.cpp
    src/jit/jit_trampolines.cpp
    src/jit/jit_deopt.cpp
    src/jit/jit_runtime.cpp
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
    src/goops_meta.cpp
    src/environments.cpp
    src/misc.cpp
    src/vm.cpp
)

add_library(guile_cpp STATIC ${GUILE_CPP_SOURCES})
add_library(guile_cpp::guile_cpp ALIAS guile_cpp)
target_compile_features(guile_cpp PUBLIC cxx_std_20)
set_target_properties(guile_cpp PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)
set(GUILE_CPP_WARN_FLAGS
    -Wall -Wextra
    -Wno-unused-parameter
)
target_compile_options(guile_cpp PRIVATE
    $<$<OR:$<CONFIG:Release>,$<CONFIG:>>:-O3>
    ${GUILE_CPP_WARN_FLAGS}
)
target_include_directories(guile_cpp PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_link_libraries(guile_cpp PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
target_compile_definitions(guile_cpp
    PUBLIC
        GUILE_CPP_RELEASE_VERSION="${PROJECT_VERSION}"
    PRIVATE
        GUILE_CPP_INSTALL_PKGDATA_DIR="${CMAKE_INSTALL_FULL_DATADIR}/guile"
        GUILE_CPP_PKGDATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/share/guile"
)

if(GUILE_CPP_IS_TOP_LEVEL)
    add_executable(guile src/main.cpp)
    target_compile_options(guile PRIVATE
        $<$<OR:$<CONFIG:Release>,$<CONFIG:>>:-O3>
        ${GUILE_CPP_WARN_FLAGS}
    )
    target_link_libraries(guile PRIVATE guile_cpp)

    enable_testing()

    if(GUILE_CPP_BUILD_TESTS)
        add_executable(guile_cpp_tests tests/cpp_tests.cpp)
        target_compile_options(guile_cpp_tests PRIVATE
            $<$<OR:$<CONFIG:Release>,$<CONFIG:>>:-O3>
            ${GUILE_CPP_WARN_FLAGS}
        )
        target_link_libraries(guile_cpp_tests PRIVATE guile_cpp)
        add_test(NAME guile_cpp_tests COMMAND guile_cpp_tests)
    endif()

    if(GUILE_CPP_BUILD_EXAMPLES)
        add_executable(guile_cpp_embed_example examples/embed.cpp)
        target_compile_options(guile_cpp_embed_example PRIVATE
            $<$<OR:$<CONFIG:Release>,$<CONFIG:>>:-O3>
            ${GUILE_CPP_WARN_FLAGS}
        )
        target_link_libraries(guile_cpp_embed_example PRIVATE guile_cpp)
        add_test(NAME guile_cpp_embed_example COMMAND guile_cpp_embed_example)
    endif()

    # Relocatable install layout (<prefix>/bin/guile automatically resolves <prefix>/share/guile/1.8)
    install(TARGETS guile guile_cpp
        EXPORT guile_cppTargets
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    )
    install(DIRECTORY include/guile_cpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )
    install(DIRECTORY share/guile
        DESTINATION ${CMAKE_INSTALL_DATADIR}
        PATTERN "Makefile.am" EXCLUDE
        PATTERN "ChangeLog-*" EXCLUDE
        PATTERN "README" EXCLUDE
    )
    install(PROGRAMS lsp/bin/guile-lsp
        DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
    install(FILES lsp/main.scm
        DESTINATION ${CMAKE_INSTALL_DATADIR}/guile/lsp
    )
    install(DIRECTORY lsp/guile-lsp
        DESTINATION ${CMAKE_INSTALL_DATADIR}/guile/lsp
    )
    install(EXPORT guile_cppTargets
        NAMESPACE guile_cpp::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/guile_cpp
    )

    set(GUILE_CPP_INSTALL_DATADIR "${CMAKE_INSTALL_DATADIR}/guile")
    configure_package_config_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/guile_cppConfig.cmake.in
        ${CMAKE_CURRENT_BINARY_DIR}/guile_cppConfig.cmake
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/guile_cpp
        PATH_VARS GUILE_CPP_INSTALL_DATADIR
    )
    write_basic_package_version_file(
        ${CMAKE_CURRENT_BINARY_DIR}/guile_cppConfigVersion.cmake
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion
    )
    install(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/guile_cppConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/guile_cppConfigVersion.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/guile_cpp
    )
endif()

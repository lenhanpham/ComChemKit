# CMake configuration for ComChemKit
cmake_minimum_required(VERSION 3.16)

# Auto-detect the C++ compiler BEFORE project() (mirrors the Makefile
# priority icpx > icpc > icc > g++, with clang++ as fallback), unless one was
# already given via -DCMAKE_CXX_COMPILER or the CXX environment variable
# (both of which CMake honours automatically and take precedence here).
# NOTE: this must stay above project(): setting it later has no effect.
if(NOT CMAKE_CXX_COMPILER)
    if(DEFINED ENV{CXX} AND NOT "$ENV{CXX}" STREQUAL "")
        set(CMAKE_CXX_COMPILER $ENV{CXX})
    else()
        foreach(_cc icpx icpc icc g++ clang++)
            find_program(_found_cxx ${_cc})
            if(_found_cxx)
                set(CMAKE_CXX_COMPILER ${_cc})
                break()
            endif()
        endforeach()
        unset(_found_cxx)
        unset(_cc)
    endif()
endif()

# Read version directly from src/utilities/version.h (single source of truth)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/utilities/version.h" _VERSION_HEADER)
string(REGEX MATCH "#define[ \t]+COMCHEMKIT_MAJOR[ \t]+([0-9]+)" _ "${_VERSION_HEADER}")
set(_CCK_MAJOR "${CMAKE_MATCH_1}")
string(REGEX MATCH "#define[ \t]+COMCHEMKIT_MINOR[ \t]+([0-9]+)" _ "${_VERSION_HEADER}")
set(_CCK_MINOR "${CMAKE_MATCH_1}")
string(REGEX MATCH "#define[ \t]+COMCHEMKIT_PATCH[ \t]+([0-9]+)" _ "${_VERSION_HEADER}")
set(_CCK_PATCH "${CMAKE_MATCH_1}")
set(COMCHEMKIT_PROJECT_VERSION "${_CCK_MAJOR}.${_CCK_MINOR}.${_CCK_PATCH}")
unset(_VERSION_HEADER)
unset(_CCK_MAJOR)
unset(_CCK_MINOR)
unset(_CCK_PATCH)

project(ComChemKit
    VERSION ${COMCHEMKIT_PROJECT_VERSION}
    DESCRIPTION "High-performance Computational Kit"
    LANGUAGES CXX
)

# Set default build type if not specified
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Choose build type" FORCE)
endif()
set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS "Debug" "Release" "MinSizeRel" "RelWithDebInfo")

# Project options
option(ENABLE_EXTRA_WARNINGS "Enable extra compiler warnings" OFF)
option(ENABLE_ASAN "Enable Address Sanitizer" OFF)
option(BUILD_FOR_CLUSTER "Build with cluster-specific optimizations" OFF)
option(STATIC_LIBSTDCXX "Link libstdc++ statically (avoids 'GLIBCXX_X.Y.Z not found' on older run nodes)" OFF)
option(BUILD_TESTING "Build unit tests and register CTest targets" ON)

# Set C++ standard
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

#Set
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Output directories
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# Define source files
set(SOURCES
    src/main.cpp
    src/core/signal_handler.cpp
    src/core/job_scheduler.cpp
    src/core/resource_manager.cpp
    src/core/file_discovery.cpp
    src/extraction/qc_extractor.cpp
    src/commands/command_system.cpp
    src/commands/command_helpers.cpp
    src/job_management/job_checker.cpp
    src/utilities/config_manager.cpp
    src/high_level/high_level_energy.cpp
    src/extraction/coord_extractor.cpp
    src/utilities/metadata.cpp
    src/input_gen/parameter_parser.cpp
    src/utilities/utils.cpp
    src/utilities/file_io.cpp
    src/ui/interactive_mode.cpp
    src/input_gen/create_input.cpp
    src/ui/help_utils.cpp
    src/thermo/thermo.cpp
    src/thermo/calc.cpp
    src/thermo/loadfile.cpp
    src/thermo/util.cpp
    src/thermo/atommass.cpp
    src/thermo/symmetry.cpp
    src/thermo/help_utils.cpp
    src/commands/command_registry.cpp
    src/commands/extract_command.cpp
    src/commands/checker_command.cpp
    src/commands/high_level_command.cpp
    src/commands/extract_au_command.cpp
    src/commands/extract_coords_command.cpp
    src/commands/create_input_command.cpp
    src/commands/thermo_command.cpp
    src/ivcoord/gaussian_ivcoord_parser.cpp
    src/ivcoord/ivcoord_runner.cpp
    src/commands/ivcoord_command.cpp
    src/rmsd/elements.cpp
    src/rmsd/linalg.cpp
    src/rmsd/geom.cpp
    src/rmsd/inertia.cpp
    src/rmsd/reorder.cpp
    src/rmsd/reflect.cpp
    src/rmsd/rmsd_io.cpp
    src/rmsd/pipeline.cpp
    src/rmsd/struct_list.cpp
    src/rmsd/matrix.cpp
    src/commands/rmsd_command.cpp
    src/commands/marcus_command.cpp
    src/marcus/marcus_input_gen.cpp
    src/marcus/marcus_auto.cpp
    src/marcus/marcus_calculator.cpp
    src/marcus/marcus_io.cpp
)

# Add Windows resource file if building on Windows
if(WIN32)
    list(APPEND SOURCES resources/icon.rc)
endif()

# Include directories
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/src)


set(HEADERS
    src/core/signal_handler.h
    src/core/job_scheduler.h
    src/core/resource_manager.h
    src/core/file_discovery.h
    src/extraction/qc_extractor.h
    src/commands/command_system.h
    src/commands/command_helpers.h
    src/job_management/job_checker.h
    src/utilities/config_manager.h
    src/high_level/high_level_energy.h
    src/extraction/coord_extractor.h
    src/utilities/metadata.h
    src/input_gen/parameter_parser.h
    src/utilities/utils.h
    src/utilities/file_io.h
    src/utilities/version.h
    src/ui/interactive_mode.h
    src/input_gen/create_input.h
    src/ui/help_utils.h
    src/thermo/thermo.h
    src/thermo/calc.h
    src/thermo/loadfile.h
    src/thermo/util.h
    src/thermo/atommass.h
    src/thermo/symmetry.h
    src/thermo/chemsys.h
    src/thermo/help_utils.h
    src/commands/icommand.h
    src/commands/command_registry.h
    src/commands/extract_command.h
    src/commands/checker_command.h
    src/commands/high_level_command.h
    src/commands/extract_au_command.h
    src/commands/extract_coords_command.h
    src/commands/create_input_command.h
    src/commands/thermo_command.h
    src/ivcoord/ivcoord_data.h
    src/ivcoord/ivcoord_parser_base.h
    src/ivcoord/gaussian_ivcoord_parser.h
    src/ivcoord/ivcoord_runner.h
    src/commands/ivcoord_command.h
    src/commands/rmsd_command.h
    src/commands/marcus_command.h
    src/marcus/marcus_types.h
    src/marcus/marcus_input_gen.h
    src/marcus/marcus_auto.h
    src/marcus/marcus_calculator.h
    src/marcus/marcus_io.h
    src/rmsd/rmsd_types.h
    src/rmsd/elements.h
    src/rmsd/linalg.h
    src/rmsd/geom.h
    src/rmsd/inertia.h
    src/rmsd/reorder.h
    src/rmsd/reflect.h
    src/rmsd/rmsd_io.h
    src/rmsd/pipeline.h
    src/rmsd/struct_list.h
    src/rmsd/matrix.h
)

# Create the executable
add_executable(cck ${SOURCES} ${HEADERS})

# Set include directories
target_include_directories(cck
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# Find required packages
find_package(Threads REQUIRED)

target_compile_definitions(cck PRIVATE
    $<$<CONFIG:Debug>:DEBUG_BUILD>
)

# Compiler and platform specific settings
if(MSVC)
    target_compile_options(cck PRIVATE
        /W4
        /EHsc
        $<$<CONFIG:Release>:/O2>
        $<$<CONFIG:Debug>:/Od /Zi>
    )
    target_compile_definitions(cck PRIVATE
        _WIN32_WINNT=0x0601  # Windows 7 minimum
        _CRT_SECURE_NO_WARNINGS
    )
else()
    target_compile_options(cck PRIVATE
        -Wall
        -Wextra
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:Debug>:-O0 -g>
    )

    if(BUILD_FOR_CLUSTER)
        target_compile_options(cck PRIVATE
            -march=x86-64-v3  # Modern CPU architecture for clusters
            -mtune=generic
        )
    endif()

    if(ENABLE_EXTRA_WARNINGS)
        target_compile_options(cck PRIVATE
            -Wpedantic
            -Wcast-align
            -Wcast-qual
            -Wconversion
            -Wdouble-promotion
            -Wformat=2
            -Winit-self
            -Wmissing-declarations
            -Wmissing-include-dirs
            -Wold-style-cast
            -Woverloaded-virtual
            -Wredundant-decls
            -Wno-shadow
            -Wno-sign-conversion
            -Wno-float-conversion
            -Wno-implicit-int-float-conversion
            -Wno-shorten-64-to-32
            -Wno-switch-default
            -Wno-undef
        )
    endif()
endif()

# Link dependencies
target_link_libraries(cck
    PRIVATE
        Threads::Threads
)

find_package(ZLIB)
if(ZLIB_FOUND)
    target_link_libraries(cck PRIVATE ZLIB::ZLIB)
    target_compile_definitions(cck PRIVATE RMSD_HAVE_ZLIB)
endif()

# Detect whether std::filesystem requires linking an extra library (e.g. -lstdc++fs
# when GCC < 9, or when Intel icpx/icpc or Clang links against a host GCC 8 libstdc++).
set(CCK_FILESYSTEM_LIBS "")
if(NOT MSVC)
    include(CheckCXXSourceCompiles)
    include(CMakePushCheckState)
    set(_CCK_FS_TEST_SRC "
        #include <filesystem>
        int main() {
            auto p = std::filesystem::current_path();
            return std::filesystem::exists(p) ? 0 : 1;
        }
    ")
    cmake_push_check_state(RESET)
    check_cxx_source_compiles("${_CCK_FS_TEST_SRC}" CCK_STD_FILESYSTEM_DIRECT)
    if(NOT CCK_STD_FILESYSTEM_DIRECT)
        set(CMAKE_REQUIRED_LIBRARIES stdc++fs)
        check_cxx_source_compiles("${_CCK_FS_TEST_SRC}" CCK_STD_FILESYSTEM_STDCXXFS)
        if(CCK_STD_FILESYSTEM_STDCXXFS)
            set(CCK_FILESYSTEM_LIBS stdc++fs)
        else()
            set(CMAKE_REQUIRED_LIBRARIES c++fs)
            check_cxx_source_compiles("${_CCK_FS_TEST_SRC}" CCK_STD_FILESYSTEM_CXXFS)
            if(CCK_STD_FILESYSTEM_CXXFS)
                set(CCK_FILESYSTEM_LIBS c++fs)
            endif()
        endif()
    endif()
    cmake_pop_check_state()
    unset(_CCK_FS_TEST_SRC)
endif()
if(CCK_FILESYSTEM_LIBS)
    target_link_libraries(cck PRIVATE ${CCK_FILESYSTEM_LIBS})
endif()

if(WIN32)
    target_link_libraries(cck PRIVATE psapi)
endif()

# Enable Address Sanitizer if requested
if(ENABLE_ASAN AND NOT MSVC)
    target_compile_options(cck PRIVATE
        -fsanitize=address
        -fno-omit-frame-pointer
    )
    target_link_options(cck PRIVATE
        -fsanitize=address
    )
endif()

# Static libstdc++ linkage: bakes libstdc++ into the binary so it runs on
# nodes with an older system libstdc++ (e.g. build with GCC 12+, run where
# only GCC 11's libstdc++.so.6 exists). Makefile equivalent: LDFLAGS += -static-libstdc++.
# Note: this does NOT cover -ltbb (Intel builds); ship TBB or module-load it at runtime.
if(STATIC_LIBSTDCXX AND NOT MSVC)
    target_link_options(cck PRIVATE
        -static-libstdc++
    )
endif()

# Set output name based on platform
if(WIN32)
    set_target_properties(cck PROPERTIES OUTPUT_NAME "cck")
else()
    set_target_properties(cck PROPERTIES OUTPUT_NAME "cck")
endif()

# Installation rules
include(GNUInstallDirs)
install(TARGETS cck
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)

# Install documentation
install(FILES
    README.MD
    DESTINATION ${CMAKE_INSTALL_DOCDIR}
)

# Testing configuration
if(BUILD_TESTING)
    enable_testing()

    # Native C++ unit tests for utilities/file_io
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/utilities/test_file_io.cpp")
        add_executable(test_file_io
            tests/utilities/test_file_io.cpp
            src/utilities/file_io.cpp
        )
        target_include_directories(test_file_io PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
        if(CCK_FILESYSTEM_LIBS)
            target_link_libraries(test_file_io PRIVATE ${CCK_FILESYSTEM_LIBS})
        endif()
        if(ENABLE_ASAN AND NOT MSVC)
            target_compile_options(test_file_io PRIVATE -fsanitize=address -fno-omit-frame-pointer)
            target_link_options(test_file_io PRIVATE -fsanitize=address)
        endif()
        add_test(NAME file_io COMMAND test_file_io)
    else()
        message(STATUS "Skipping test_file_io: tests/utilities/test_file_io.cpp not found")
    endif()

    # Native C++ unit tests for core runtime layer
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/core/test_core.cpp")
        add_executable(test_core
            tests/core/test_core.cpp
            src/core/signal_handler.cpp
            src/core/job_scheduler.cpp
            src/core/resource_manager.cpp
            src/core/file_discovery.cpp
        )
        target_include_directories(test_core PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
        if(CCK_FILESYSTEM_LIBS)
            target_link_libraries(test_core PRIVATE ${CCK_FILESYSTEM_LIBS})
        endif()
        if(ENABLE_ASAN AND NOT MSVC)
            target_compile_options(test_core PRIVATE -fsanitize=address -fno-omit-frame-pointer)
            target_link_options(test_core PRIVATE -fsanitize=address)
        endif()
        add_test(NAME core COMMAND test_core)
    else()
        message(STATUS "Skipping test_core: tests/core/test_core.cpp not found")
    endif()

    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/marcus/test_report.py")
            add_test(NAME marcus_report
                COMMAND ${CMAKE_COMMAND} -E env "CCK_BINARY=$<TARGET_FILE:cck>"
                        ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/marcus/test_report.py)
        endif()
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/marcus/test_auto.py")
            add_test(NAME marcus_auto
                COMMAND ${CMAKE_COMMAND} -E env "CCK_BINARY=$<TARGET_FILE:cck>"
                        ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/marcus/test_auto.py)
        endif()
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/high_level/test_high_level.py")
            add_test(NAME high_level
                COMMAND ${CMAKE_COMMAND} -E env "CCK_BINARY=$<TARGET_FILE:cck>"
                        ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/high_level/test_high_level.py)
        endif()
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/extract-xyz/test_xyz.py")
            add_test(NAME extract_xyz
                COMMAND ${CMAKE_COMMAND} -E env "CCK_BINARY=$<TARGET_FILE:cck>"
                        ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/extract-xyz/test_xyz.py)
        endif()
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/gaussian/test_extract.py")
            add_test(NAME extract
                COMMAND ${CMAKE_COMMAND} -E env "CCK_BINARY=$<TARGET_FILE:cck>"
                        ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/gaussian/test_extract.py)
        endif()
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/job_checker/test_checker.py")
            add_test(NAME job_checker
                COMMAND ${CMAKE_COMMAND} -E env "CCK_BINARY=$<TARGET_FILE:cck>"
                        ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/job_checker/test_checker.py)
        endif()
    endif()
endif()

# Print configuration summary
message(STATUS "")
message(STATUS "ComChemKit Configuration Summary")
message(STATUS "=======================================")
message(STATUS "Version:          ${PROJECT_VERSION}")
message(STATUS "Build type:       ${CMAKE_BUILD_TYPE}")
message(STATUS "C++ Standard:     ${CMAKE_CXX_STANDARD}")
message(STATUS "Compiler:         ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "Platform:         ${CMAKE_SYSTEM_NAME}")
message(STATUS "Install prefix:   ${CMAKE_INSTALL_PREFIX}")
message(STATUS "")
message(STATUS "Options:")
message(STATUS "  Extra warnings: ${ENABLE_EXTRA_WARNINGS}")
message(STATUS "  ASAN enabled:   ${ENABLE_ASAN}")
message(STATUS "  Cluster build:  ${BUILD_FOR_CLUSTER}")
message(STATUS "  Static libstdc++: ${STATIC_LIBSTDCXX}")
message(STATUS "  Build tests:    ${BUILD_TESTING}")
message(STATUS "")

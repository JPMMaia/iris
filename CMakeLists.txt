cmake_minimum_required(VERSION 3.28)

cmake_policy(SET CMP0207 NEW)

project(Iris LANGUAGES C CXX)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

set(CMAKE_CXX_SCAN_FOR_MODULES ON)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_MODULE_STD OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(InstallRequiredSystemLibraries)

include("Scripts/compile_cxx_header_unit.cmake")
include("Scripts/compile_cpp_std_module.cmake")
include("Scripts/module_exports.cmake")
include("Scripts/compiler_rt_builtins.cmake")
include("Scripts/tests_main_library.cmake")

include(CTest)

find_package(Git QUIET)
if (GIT_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/.git")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" describe --always --dirty --abbrev=12
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        OUTPUT_VARIABLE IRIS_BUILD_ID
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
endif ()

if (NOT IRIS_BUILD_ID)
    set(IRIS_BUILD_ID "${PROJECT_VERSION}-unknown")
endif ()

message(STATUS "Iris build id: ${IRIS_BUILD_ID}")

if (MSVC)
    add_compile_options("/EHsc")
    # Translation units that switch over Type_reference exceed the default COFF section
    # limit (C1128); every added variant alternative brings more of them over the line.
    add_compile_options("/bigobj")
else ()
    if (CMAKE_DEBUG_TYPE STREQUAL "Debug")
        add_compile_options("-gdwarf-4")
        add_compile_options("-fPIC")
    endif ()
endif ()

add_subdirectory("External")
add_subdirectory("Tools/code_generator")
add_subdirectory("Tools/tests_result_replacer")
add_subdirectory("Source")

add_custom_target(
    Generate_code_after_core_update DEPENDS
        Generate_json_serializer_code
        Generate_h_core_typescript_interface
        Generate_h_core_typescript_intermediate_representation
        Generate_h_core_expressions_visitor
        Generate_h_natvis_soa_array
    Generate_h_natvis_soa_array_view
)

install(DIRECTORY "share/iris" TYPE DATA CONFIGURATIONS Debug Release)

# Builds share/iris/lib/iris_builtins.lib, the 128-bit integer helpers (__divti3 and
# friends) that Decimal7-Decimal18 arithmetic lowers to. Windows only.
iris_add_compiler_rt_builtins_library()

# Builds share/iris/lib/iris_tests_main{,_debug}.lib, the prebuilt test runner that test-mode
# builds link instead of compiling share/iris/source/tests_main.cpp each time. Windows only.
iris_add_tests_main_library()

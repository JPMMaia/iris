add_library(clang_target STATIC)
target_include_directories(clang_target PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(clang_target PRIVATE llvm_target)
target_sources(clang_target PUBLIC FILE_SET modules TYPE CXX_MODULES
   FILES "clang.cppm"
)


find_package(Clang CONFIG REQUIRED)
target_include_directories(clang_target PRIVATE ${CLANG_INCLUDE_DIRS})

if (MSVC)
   target_compile_options(clang_target PUBLIC "/D_SCL_SECURE_NO_WARNINGS")
endif ()

if(WIN32)
   target_link_libraries(
      clang_target
      PRIVATE
      clangBasic
      clangCodeGen
      clangDriver
      libclang
   )
else()

   find_library(clang_library clang REQUIRED)
   target_link_libraries(clang_target PRIVATE ${clang_library})

   find_library(clang_cpp_library clang-cpp REQUIRED)
   target_link_libraries(clang_target PRIVATE ${clang_cpp_library})

   find_library(llvm_library LLVM REQUIRED)
   target_link_libraries(clang_target PRIVATE ${llvm_library})

endif()

if (WIN32)
   find_program(PROGRAM_CLANG_CL "clang-cl.exe" REQUIRED)
   install(FILES ${PROGRAM_CLANG_CL} TYPE BIN CONFIGURATIONS Debug Release)

   # clang-cl looks for its resource directory (intrinsic headers such as emmintrin.h) in
   # <clang-cl directory>/lib/clang/<major version>. Without it, it falls back to MSVC's intrinsic
   # headers, which only declare the SSE intrinsics, and anything that uses them (for example
   # wmemcmp in the UCRT's wchar.h) fails to link. Keep the same relative layout next to the copy.
   cmake_path(GET PROGRAM_CLANG_CL PARENT_PATH PROGRAM_CLANG_CL_DIRECTORY)
   set(CLANG_RESOURCE_PARENT_DIRECTORY "${PROGRAM_CLANG_CL_DIRECTORY}/lib/clang")
   if (NOT EXISTS "${CLANG_RESOURCE_PARENT_DIRECTORY}")
      message(FATAL_ERROR "Could not find the clang resource directory next to '${PROGRAM_CLANG_CL}': '${CLANG_RESOURCE_PARENT_DIRECTORY}' does not exist")
   endif ()
   install(DIRECTORY "${CLANG_RESOURCE_PARENT_DIRECTORY}" DESTINATION bin/lib CONFIGURATIONS Debug Release)

   add_custom_command(
      TARGET clang_target
      POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${PROGRAM_CLANG_CL} ${CMAKE_BINARY_DIR}/bin/$<CONFIG>/clang-cl.exe
      COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${CLANG_RESOURCE_PARENT_DIRECTORY}" ${CMAKE_BINARY_DIR}/bin/$<CONFIG>/lib/clang
      COMMAND ${CMAKE_COMMAND} -DPROGRAM="${PROGRAM_CLANG_CL}" -DDESTINATION="${CMAKE_BINARY_DIR}/bin/$<CONFIG>" -P "${CMAKE_SOURCE_DIR}/Scripts/copy_runtime_dependencies.cmake"
   )
else()
   find_program(PROGRAM_CLANG "clang++" REQUIRED)
   install(FILES ${PROGRAM_CLANG} TYPE BIN CONFIGURATIONS Debug Release)

   add_custom_command(
      TARGET clang_target
      POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different ${PROGRAM_CLANG} ${CMAKE_BINARY_DIR}/Source/Compiler/clang++
   )
endif ()

compile_cxx_header_unit(clang_target "clang.h" "angle" "clang/clang.h" "clang.unit" "")

# tests_main_library.cmake
#
# Provides iris_add_tests_main_library(), which prebuilds share/iris/source/tests_main.cpp (the
# runner that every `iris test` executable links) into share/iris/lib/iris_tests_main.lib and
# share/iris/lib/iris_tests_main_debug.lib.
#
# Problem: in test mode the builder compiled tests_main.cpp with clang into a fresh build
# directory every time, and lld then ran LTO code generation on the resulting bitcode. That cost
# about 5.5 s per clean test build, while the Iris code being tested usually takes well under 1 s.
#
# Solution: compile it once, here, to native objects. The builder links the prebuilt archive when
# it targets the host and the archive is at least as new as tests_main.cpp, and otherwise falls
# back to compiling it on demand (see use_prebuilt_tests_main in Source/Compiler/Builder.cpp).
#
# The two variants must match what Clang_compiler.cpp passes for an artifact's own C++ code: /MDd
# with -g for debug builds, /MD with -O2 otherwise. The objects keep their /DEFAULTLIB directives;
# they name the same CRT that the iris linker already puts on the line.
#
# Only has effect on Windows; elsewhere the builder keeps compiling tests_main.cpp on demand.

# iris_add_tests_main_library()
#
# Defines the Iris_tests_main_library target (built as part of ALL) and installs the resulting
# archives into share/iris/lib.
function(iris_add_tests_main_library)
   if (NOT WIN32)
      return()
   endif ()

   find_program(IRIS_BUILTINS_CLANG_CL "clang-cl.exe" REQUIRED)
   find_program(IRIS_BUILTINS_LLVM_LIB "llvm-lib.exe" REQUIRED)

   set(_iris_tests_main_source "${CMAKE_SOURCE_DIR}/share/iris/source/tests_main.cpp")
   set(_iris_tests_main_object_directory "${CMAKE_BINARY_DIR}/tests-main")

   # Same location as iris_builtins.lib, so get_builtins_library_directory() finds both.
   set(_iris_tests_main_library_directory "${CMAKE_BINARY_DIR}/bin/share/iris/lib")

   set(_iris_tests_main_libraries)

   foreach (_iris_tests_main_variant IN ITEMS release debug)
      if (_iris_tests_main_variant STREQUAL "debug")
         set(_iris_tests_main_suffix "_debug")
         set(_iris_tests_main_flags /MDd /Z7)
      else ()
         set(_iris_tests_main_suffix "")
         set(_iris_tests_main_flags /MD -O2)
      endif ()

      set(_iris_tests_main_object "${_iris_tests_main_object_directory}/tests_main${_iris_tests_main_suffix}.obj")
      set(_iris_tests_main_library "${_iris_tests_main_library_directory}/iris_tests_main${_iris_tests_main_suffix}.lib")

      add_custom_command(
         OUTPUT "${_iris_tests_main_object}"
         COMMAND ${CMAKE_COMMAND} -E make_directory "${_iris_tests_main_object_directory}"
         COMMAND "${IRIS_BUILTINS_CLANG_CL}"
            -c /std:c++20 /EHsc ${_iris_tests_main_flags}
            -o "${_iris_tests_main_object}"
            "${_iris_tests_main_source}"
         DEPENDS "${_iris_tests_main_source}"
         COMMENT "Building tests_main.cpp (${_iris_tests_main_variant}) with clang-cl"
         VERBATIM
      )

      add_custom_command(
         OUTPUT "${_iris_tests_main_library}"
         COMMAND ${CMAKE_COMMAND} -E make_directory "${_iris_tests_main_library_directory}"
         COMMAND "${IRIS_BUILTINS_LLVM_LIB}" "/OUT:${_iris_tests_main_library}" "${_iris_tests_main_object}"
         DEPENDS "${_iris_tests_main_object}"
         COMMENT "Archiving iris_tests_main${_iris_tests_main_suffix}.lib"
         VERBATIM
      )

      list(APPEND _iris_tests_main_libraries "${_iris_tests_main_library}")
   endforeach ()

   add_custom_target(Iris_tests_main_library ALL DEPENDS ${_iris_tests_main_libraries})

   install(FILES ${_iris_tests_main_libraries} DESTINATION "share/iris/lib" CONFIGURATIONS Debug Release)
endfunction()

# SPDX-License-Identifier: MIT
# CEF exposes a dlopen-based wrapper on macOS, and a linkable libcef on Linux.
function(suitecut_link_cef_test target)
  target_link_libraries(${target} PRIVATE libcef_dll_wrapper ${CEF_STANDARD_LIBS})
  if(APPLE)
    target_compile_definitions(${target} PRIVATE
      SUITECUT_TEST_CEF_LIBRARY="${CEF_ROOT}/Release/Chromium Embedded Framework.framework/Chromium Embedded Framework")
  else()
    target_link_libraries(${target} PRIVATE libcef_lib)
    set_target_properties(${target} PROPERTIES BUILD_RPATH "$ORIGIN")
  endif()
endfunction()

# Registers the check native-<name>, built as suitecut-<name>-test.
#   CEF         CEF's target properties, headers, library and wrapper
#   CXX20       compile as C++20
#   ASSERTS     keep assert() in Release builds
#   EXCEPTIONS  compile with exceptions
#   STRICT      warnings are errors
#   SOURCES     the test source and the engine sources it compiles in
#   LIBS        further libraries to link
#   ARGS        arguments for the test command
function(suitecut_check name)
  cmake_parse_arguments(PARSE_ARGV 1 check "CEF;CXX20;ASSERTS;EXCEPTIONS;STRICT" "" "SOURCES;LIBS;ARGS")
  set(target suitecut-${name}-test)
  add_executable(${target} ${check_SOURCES})
  if(check_CEF)
    SET_EXECUTABLE_TARGET_PROPERTIES(${target})
  endif()
  if(check_CXX20)
    target_compile_features(${target} PRIVATE cxx_std_20)
  endif()
  set(options)
  if(check_ASSERTS)
    list(APPEND options -UNDEBUG)
  endif()
  if(check_EXCEPTIONS)
    list(APPEND options -fexceptions)
  endif()
  if(check_STRICT)
    list(APPEND options -Wall -Wextra -Werror)
  endif()
  if(options)
    target_compile_options(${target} PRIVATE ${options})
  endif()
  if(check_CEF)
    target_include_directories(${target} SYSTEM PRIVATE "${CEF_ROOT}")
    target_link_libraries(${target} libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS} ${check_LIBS})
    set_target_properties(${target} PROPERTIES BUILD_RPATH "$ORIGIN")
  elseif(check_LIBS)
    target_link_libraries(${target} PRIVATE ${check_LIBS})
  endif()
  add_test(NAME native-${name} COMMAND ${target} ${check_ARGS})
endfunction()

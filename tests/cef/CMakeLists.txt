# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.20)
project(SuiteCutCEFRegressions LANGUAGES NONE)
include(CTest)
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
set(SUITECUT_CEF_ENGINE "" CACHE FILEPATH "Actual compiled CEF executable")
set(SUITECUT_CLIENT_BUILD "" CACHE PATH "Compiled client regression binaries")
set(SUITECUT_FFMPEG "" CACHE FILEPATH "Runtime ffmpeg")
set(SUITECUT_FFPROBE "" CACHE FILEPATH "Runtime ffprobe")
option(SUITECUT_CEF_REAL_BROWSER_TESTS "Register full real-browser qualification" OFF)
if(BUILD_TESTING)
  add_test(NAME cef.harness.unit COMMAND "${Python3_EXECUTABLE}" -m unittest discover
    -s "${CMAKE_CURRENT_SOURCE_DIR}/unit" -p "test_*.py")
  set_tests_properties(cef.harness.unit PROPERTIES TIMEOUT 120 LABELS "cef;harness;unit")
  add_test(NAME cef.catalogue COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}" --list)
  set_tests_properties(cef.catalogue PROPERTIES TIMEOUT 30 LABELS "cef;harness;catalogue")
  if(SUITECUT_CEF_REAL_BROWSER_TESTS)
    foreach(required IN ITEMS SUITECUT_CEF_ENGINE SUITECUT_FFMPEG SUITECUT_FFPROBE)
      if(NOT EXISTS "${${required}}" OR IS_DIRECTORY "${${required}}")
        message(FATAL_ERROR "${required} must name the actual executable; no skips or browser fallback")
      endif()
    endforeach()
    foreach(binary IN ITEMS native-client-real-browser suitecut-native-cross_browser_features
        suitecut-native-cef_artifact_workflows suitecut-native-cef_restricted_bootstrap suitecut-native-cef_media_workflows
        suitecut-native-cef_saved_profiles suitecut-native-code_mode_workflows
        suitecut-native-cef_hidden_pages suitecut-native-cef_hidden_media
        suitecut-native-cef_tracking_contract suitecut-native-cef_open_tabs
        suitecut-native-agent_actions
        suitecut-native-agent_names
        suitecut-native-agent_reads suitecut-native-agent_effects
        suitecut-native-element_waits
        suitecut-native-popup_and_screen)
      if(NOT EXISTS "${SUITECUT_CLIENT_BUILD}/${binary}")
        message(FATAL_ERROR "Missing C++ workflow: ${SUITECUT_CLIENT_BUILD}/${binary}; build client-cef-binaries")
      endif()
    endforeach()
    add_test(NAME cef.browser.full COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}"
      --engine "${SUITECUT_CEF_ENGINE}" --client-build "${SUITECUT_CLIENT_BUILD}"
      --ffmpeg "${SUITECUT_FFMPEG}" --ffprobe "${SUITECUT_FFPROBE}"
      --profile full --workers 2 --seed 211)
    set_tests_properties(cef.browser.full PROPERTIES TIMEOUT 1800 PROCESSORS 2
      RUN_SERIAL TRUE LABELS "cef;integration;browser")
  endif()
endif()

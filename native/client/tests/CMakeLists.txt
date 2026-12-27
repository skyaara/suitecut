# SPDX-License-Identifier: MIT
# Explicit inventories: deleting or misspelling a test is a configure error.
# Keep runtime outputs compatible with the standalone browser qualification runner.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
# Only white-box tests see these private headers; consumers see include/ alone.
add_library(suitecut_client_test_internals INTERFACE)
target_include_directories(suitecut_client_test_internals INTERFACE
  "${PROJECT_SOURCE_DIR}/src/transport" "${PROJECT_SOURCE_DIR}/src/wire"
  "${PROJECT_SOURCE_DIR}/src/backends/chromium" "${PROJECT_SOURCE_DIR}/src/backends/firefox"
  "${PROJECT_SOURCE_DIR}/src/agent")
# ASan and UBSan make the unit tests several times slower (simple_agent_test
# runs past a minute under them), so sanitizer builds get more time.
if(SUITECUT_CLIENT_SANITIZERS)
  set(suitecut_unit_timeout 600)
else()
  set(suitecut_unit_timeout 60)
endif()
find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME client_layout COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/check-layout.py")
  add_test(NAME client_layout_negative_controls COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/architecture/test_layout.py")
  set_tests_properties(client_layout client_layout_negative_controls PROPERTIES
    TIMEOUT 30 LABELS "client;architecture")
  # Checks the checker, not the SDK: CI skips the local-only label (docs/ci.md).
  set_property(TEST client_layout_negative_controls APPEND PROPERTY LABELS local-only)
endif()
set(client_unit_sources
  unit/agent_test.cpp
  unit/bidi_har_test.cpp
  unit/bidi_value_test.cpp
  unit/browser_facade_test.cpp
  unit/cdp_browser_events_test.cpp
  unit/code_mode_test.cpp
  unit/control_cli_test.cpp
  unit/control_name_test.cpp
  unit/credentials_test.cpp
  unit/decoder_test.cpp
  unit/fuzz_agent_observation_test.cpp
  unit/fuzz_json_decoder_test.cpp
  unit/image_test.cpp
  unit/json_test.cpp
  unit/network_body_transport_test.cpp
  unit/observation_test.cpp
  unit/review_c_abi_wait_test.cpp
  unit/simple_agent_test.cpp
  unit/transport_lifecycle_test.cpp
  unit/visual_test.cpp
)
foreach(fixture IN ITEMS transport_fake_engine browser_facade_engine)
  add_executable(${fixture} support/${fixture}.cpp)
  target_link_libraries(${fixture} PRIVATE SuiteCut::Client)
endforeach()

foreach(source IN LISTS client_unit_sources)
  get_filename_component(name "${source}" NAME_WE)
  add_executable(${name} "${source}")
  target_link_libraries(${name} PRIVATE SuiteCut::Client suitecut_client_test_internals)
  if(name STREQUAL "credentials_test" OR name STREQUAL "control_cli_test" OR name STREQUAL "bidi_har_test")
    target_link_libraries(${name} PRIVATE OpenSSL::Crypto)
  elseif(name STREQUAL "image_test")
    target_link_libraries(${name} PRIVATE ZLIB::ZLIB)
  endif()
  if(name STREQUAL "bidi_har_test" AND BUILD_SHARED_LIBS)
    # Mach-O two-level namespaces do not interpose mocks inside a shared library.
    target_sources(${name} PRIVATE "${PROJECT_SOURCE_DIR}/src/backends/firefox/bidi_har.cpp")
  endif()
  if(name STREQUAL "control_cli_test")
    target_sources(${name} PRIVATE "${PROJECT_SOURCE_DIR}/examples/control_cli.cpp")
    target_include_directories(${name} PRIVATE "${PROJECT_SOURCE_DIR}/examples")
  endif()
  if(name STREQUAL "browser_facade_test")
    add_test(NAME ${name} COMMAND ${name} $<TARGET_FILE:browser_facade_engine>)
    add_dependencies(${name} browser_facade_engine)
  elseif(name STREQUAL "transport_lifecycle_test" OR name STREQUAL "network_body_transport_test")
    add_test(NAME ${name} COMMAND ${name} $<TARGET_FILE:transport_fake_engine>)
    add_dependencies(${name} transport_fake_engine)
  else()
    add_test(NAME ${name} COMMAND ${name})
  endif()
  # Assertions stay enabled even in Release; future assert-based tests cannot go green silently.
  if(MSVC)
    target_compile_options(${name} PRIVATE /UNDEBUG)
  else()
    target_compile_options(${name} PRIVATE -UNDEBUG)
  endif()
  set_tests_properties(${name} PROPERTIES TIMEOUT ${suitecut_unit_timeout} LABELS "client;unit")
endforeach()
add_executable(embed_header_test unit/embed_header_test.c)
target_link_libraries(embed_header_test PRIVATE SuiteCut::Client)
add_test(NAME embed_header_test COMMAND embed_header_test)
set_tests_properties(embed_header_test PROPERTIES TIMEOUT ${suitecut_unit_timeout} LABELS "client;unit;abi")
add_test(NAME package_version_test COMMAND "${CMAKE_COMMAND}"
  "-DVERSION_FILE=${PROJECT_BINARY_DIR}/SuiteCutClientConfigVersion.cmake"
  "-DVERSION=${PROJECT_VERSION}" -P "${CMAKE_CURRENT_SOURCE_DIR}/unit/package_version_test.cmake")
set_tests_properties(package_version_test PROPERTIES TIMEOUT 30 LABELS "client;unit;abi")
# An app built with the first embed.h, on today's library.
add_executable(embed_first_release_test unit/embed_first_release_test.c)
target_link_libraries(embed_first_release_test PRIVATE SuiteCut::Client)
add_test(NAME embed_first_release_test COMMAND embed_first_release_test)
set_tests_properties(embed_first_release_test PROPERTIES TIMEOUT ${suitecut_unit_timeout} LABELS "client;unit;abi")
add_executable(c_abi_test unit/c_abi_test.c)
target_link_libraries(c_abi_test PRIVATE SuiteCut::Client)
add_test(NAME c_abi_test COMMAND c_abi_test)
set_tests_properties(c_abi_test PROPERTIES TIMEOUT ${suitecut_unit_timeout} LABELS "client;unit;abi")

# The session service against a fake engine: protocol 0 as embedding apps
# send it, and protocol 1. They need the service, so they are built
# with it.
if(TARGET suitecut-shared-session)
  add_executable(session_fake_engine support/session_fake_engine.cpp)
  target_link_libraries(session_fake_engine PRIVATE SuiteCut::Client)
  if(APPLE)
    # It sends real IOSurface frames to a view's bootstrap name.
    target_link_libraries(session_fake_engine PRIVATE "-framework CoreFoundation" "-framework IOSurface")
  endif()
  add_executable(shared_session_test unit/shared_session_test.cpp)
  target_include_directories(shared_session_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/support")
  target_link_libraries(shared_session_test PRIVATE SuiteCut::Client)
  target_compile_options(shared_session_test PRIVATE -UNDEBUG)
  add_dependencies(shared_session_test session_fake_engine suitecut-shared-session)
  add_test(NAME shared_session_test COMMAND shared_session_test
    $<TARGET_FILE:suitecut-shared-session> $<TARGET_FILE:session_fake_engine>)
  # The same checks with protocol 1 off: the service as protocol 0 hosts know it.
  add_test(NAME shared_session_protocol0_only_test COMMAND shared_session_test
    $<TARGET_FILE:suitecut-shared-session> $<TARGET_FILE:session_fake_engine> --protocol-1 off)
  add_executable(session_protocol_test unit/session_protocol_test.cpp)
  target_include_directories(session_protocol_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/support")
  target_link_libraries(session_protocol_test PRIVATE SuiteCut::Client)
  target_compile_options(session_protocol_test PRIVATE -UNDEBUG)
  if(APPLE)
    # Its views check receives the fake engine's IOSurface frames and releases them. A static
    # client library brings CoreFoundation with it; a shared one does not.
    target_link_libraries(session_protocol_test PRIVATE "-framework IOSurface"
      "-framework CoreFoundation")
  endif()
  add_dependencies(session_protocol_test session_fake_engine suitecut-session)
  add_test(NAME session_protocol_test COMMAND session_protocol_test
    $<TARGET_FILE:suitecut-session> $<TARGET_FILE:session_fake_engine>)
  add_executable(session_profiles_test unit/session_profiles_test.cpp)
  target_include_directories(session_profiles_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/support")
  target_link_libraries(session_profiles_test PRIVATE SuiteCut::Client)
  target_compile_options(session_profiles_test PRIVATE -UNDEBUG)
  add_dependencies(session_profiles_test session_fake_engine suitecut-session)
  add_test(NAME session_profiles_test COMMAND session_profiles_test
    $<TARGET_FILE:suitecut-session> $<TARGET_FILE:session_fake_engine>)
  # embed.h, as an app uses it, against the service and the fake engine.
  add_executable(embed_test unit/embed_test.cpp)
  target_include_directories(embed_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/support")
  target_link_libraries(embed_test PRIVATE SuiteCut::Client)
  if(APPLE)
    target_link_libraries(embed_test PRIVATE "-framework IOSurface")
  endif()
  target_compile_options(embed_test PRIVATE -UNDEBUG)
  add_dependencies(embed_test session_fake_engine suitecut-session)
  add_test(NAME embed_test COMMAND embed_test $<TARGET_FILE:suitecut-session> $<TARGET_FILE:session_fake_engine>)
  set_tests_properties(shared_session_test shared_session_protocol0_only_test session_protocol_test session_profiles_test embed_test
    PROPERTIES TIMEOUT 180 LABELS "client;unit;session")
  # suitecut-native-control as an MCP server: its agents' files root.
  if(TARGET suitecut-native-control)
    add_executable(control_files_test unit/control_files_test.cpp)
    target_include_directories(control_files_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/support")
    target_link_libraries(control_files_test PRIVATE SuiteCut::Client)
    target_compile_options(control_files_test PRIVATE -UNDEBUG)
    add_dependencies(control_files_test session_fake_engine suitecut-native-control)
    add_test(NAME control_files_test COMMAND control_files_test
      $<TARGET_FILE:suitecut-native-control> $<TARGET_FILE:session_fake_engine>)
    set_tests_properties(control_files_test PROPERTIES TIMEOUT 180 LABELS "client;unit;session")
  endif()
endif()

set(client_integration_sources
  integration/agent_actions.cpp
  integration/agent_effects.cpp
  integration/agent_names.cpp
  integration/element_waits.cpp
  integration/popup_and_screen.cpp
  integration/agent_reads.cpp
  integration/cef_artifact_workflows.cpp
  integration/cef_hidden_media.cpp
  integration/cef_hidden_pages.cpp
  integration/cef_media_workflows.cpp
  integration/cef_open_tabs.cpp
  integration/cef_restricted_bootstrap.cpp
  integration/cef_saved_profiles.cpp
  integration/cef_tracking_contract.cpp
  integration/chromium_attach.cpp
  integration/chromium_real_browser.cpp
  integration/chromium_workflows.cpp
  integration/code_mode_workflows.cpp
  integration/cross_browser_features.cpp
  integration/firefox_attach.cpp
  integration/firefox_drag_workflows.cpp
  integration/firefox_workflows.cpp
  integration/gap_agent_workflows.cpp
  integration/media_workflows.cpp
  integration/real_browser.cpp
  integration/tls_workflows.cpp
)
set(client_integration_targets)
foreach(source IN LISTS client_integration_sources)
  get_filename_component(name "${source}" NAME_WE)
  if(name STREQUAL "real_browser")
    set(target native-client-real-browser)
  elseif(name STREQUAL "chromium_real_browser")
    set(target suitecut-native-chromium-real-browser)
  elseif(name STREQUAL "chromium_workflows")
    set(target suitecut-native-chromium-workflows)
  elseif(name STREQUAL "chromium_attach")
    set(target suitecut-native-chromium-attach)
  else()
    set(target suitecut-native-${name})
  endif()
  add_executable(${target} "${source}")
  target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/support")
  target_link_libraries(${target} PRIVATE SuiteCut::Client suitecut_client_test_internals)
  list(APPEND client_integration_targets ${target})
endforeach()
# Browser workflows run through tests/cef's supervisor, not an ambient browser.
add_custom_target(client-integration-binaries DEPENDS ${client_integration_targets})
add_custom_target(client-unit-binaries DEPENDS c_abi_test embed_header_test)
foreach(source IN LISTS client_unit_sources)
  get_filename_component(name "${source}" NAME_WE)
  add_dependencies(client-unit-binaries ${name})
endforeach()
if(TARGET embed_test)
  add_dependencies(client-unit-binaries shared_session_test session_protocol_test embed_test)
endif()
if(TARGET control_files_test)
  add_dependencies(client-unit-binaries control_files_test)
endif()
add_custom_target(client-cef-binaries DEPENDS native-client-real-browser
  suitecut-native-cross_browser_features suitecut-native-cef_artifact_workflows
  suitecut-native-cef_restricted_bootstrap suitecut-native-cef_media_workflows
  suitecut-native-cef_saved_profiles suitecut-native-code_mode_workflows
  suitecut-native-cef_hidden_pages suitecut-native-cef_hidden_media
  suitecut-native-cef_tracking_contract suitecut-native-cef_open_tabs
  suitecut-native-agent_actions
  suitecut-native-agent_reads suitecut-native-agent_effects
  suitecut-native-agent_names
  suitecut-native-element_waits
  suitecut-native-popup_and_screen)
# Real-engine tests through embed.h. They need a SuiteCut runtime (an .app or
# a directory with suitecut-browser and suitecut-session), so they exist only
# when one is named:
#   cmake -DSUITECUT_EMBED_RUNTIME=/path/to/SuiteCut.app ... && ctest -L embed-frames
#   ... && ctest -L embed-host-events
# Each starts its own session with a fresh folder and profile. Not in
# tests/cef/manifests/cpp.json, whose cases have no platform field.
set(SUITECUT_EMBED_RUNTIME "" CACHE PATH "A SuiteCut runtime for the opt-in embed real-engine tests")
# Host events (loading, titles, stop, dialogs as prompts, cursor, IME, edits,
# popups): Linux and macOS, headless.
add_executable(suitecut-native-cef_host_events integration/cef_host_events.cpp)
target_include_directories(suitecut-native-cef_host_events PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/support")
target_link_libraries(suitecut-native-cef_host_events PRIVATE SuiteCut::Client OpenSSL::SSL OpenSSL::Crypto)
add_dependencies(client-cef-binaries suitecut-native-cef_host_events)
if(SUITECUT_EMBED_RUNTIME)
  add_test(NAME cef_host_events COMMAND suitecut-native-cef_host_events "${SUITECUT_EMBED_RUNTIME}"
    "${CMAKE_CURRENT_BINARY_DIR}/cef_host_events")
  set_tests_properties(cef_host_events PROPERTIES TIMEOUT 240 LABELS "cef;embed-host-events" RUN_SERIAL TRUE)
endif()
# Frames: macOS only.
if(APPLE)
  add_executable(suitecut-native-cef_embed_frames integration/cef_embed_frames.cpp)
  target_include_directories(suitecut-native-cef_embed_frames PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/support")
  target_link_libraries(suitecut-native-cef_embed_frames PRIVATE SuiteCut::Client "-framework IOSurface")
  add_dependencies(client-cef-binaries suitecut-native-cef_embed_frames)
  if(SUITECUT_EMBED_RUNTIME)
    add_test(NAME cef_embed_frames COMMAND suitecut-native-cef_embed_frames "${SUITECUT_EMBED_RUNTIME}"
      "${CMAKE_CURRENT_BINARY_DIR}/cef_embed_frames")
    set_tests_properties(cef_embed_frames PROPERTIES TIMEOUT 240 LABELS "cef;embed-frames"
      RUN_SERIAL TRUE)
  endif()
endif()

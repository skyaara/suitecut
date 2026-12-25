cmake_minimum_required(VERSION 3.21)
# macOS 14 is the oldest release the engine, its helpers and the embed kit
# support. CEF's own CMake asks for 13.0; it is raised below to match.
set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0" CACHE STRING "Minimum macOS version")
project(suitecut_browser LANGUAGES C CXX)
# Sources include each other from the engine root, as "network/network_controls.h".
include_directories("${CMAKE_CURRENT_SOURCE_DIR}")
# Finds a source by its file name in the one domain folder that holds it, for
# the test loops below that name their checks across several domains.
function(suitecut_engine_source out name)
  file(GLOB found RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/*/${name}")
  list(LENGTH found count)
  if(NOT count EQUAL 1)
    message(FATAL_ERROR "Expected one engine source named ${name}, found: ${found}")
  endif()
  set(${out} "${found}" PARENT_SCOPE)
endfunction()
if(APPLE)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  enable_language(OBJCXX)
endif()
if(WIN32)
  message(FATAL_ERROR "Windows packaging and sandbox support are not yet implemented. Do not ship an unsandboxed substitute.")
endif()
if(NOT IS_ABSOLUTE "${CEF_ROOT}")
  message(FATAL_ERROR "Pass -DCEF_ROOT=/absolute/path/to/a/CEF/binary/distribution")
endif()
# The manifest is the single version pin; do not silently build against a different SDK.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/cef-build.json" SUITECUT_CEF_MANIFEST)
string(JSON SUITECUT_CEF_VERSION GET "${SUITECUT_CEF_MANIFEST}" cefVersion)
if(NOT EXISTS "${CEF_ROOT}/include/cef_version.h")
  message(FATAL_ERROR "CEF_ROOT must contain include/cef_version.h from the pinned SDK")
endif()
file(STRINGS "${CEF_ROOT}/include/cef_version.h" SUITECUT_CEF_VERSION_LINE
  REGEX "^#define CEF_VERSION \"[^\"]+\"")
string(REGEX MATCH "\"([^\"]+)\"" SUITECUT_CEF_VERSION_MATCH "${SUITECUT_CEF_VERSION_LINE}")
if(NOT "${CMAKE_MATCH_1}" STREQUAL "${SUITECUT_CEF_VERSION}")
  message(FATAL_ERROR "CEF SDK version must be ${SUITECUT_CEF_VERSION}; found ${CMAKE_MATCH_1}")
endif()
list(APPEND CMAKE_MODULE_PATH "${CEF_ROOT}/cmake")
set(USE_SANDBOX ON CACHE BOOL "Keep Chromium renderer sandbox enabled" FORCE)
find_package(CEF REQUIRED)
if(APPLE)
  # CEF set a plain variable of 13.0 over the cache entry; take the cache.
  set(suitecut_macos_minimum "$CACHE{CMAKE_OSX_DEPLOYMENT_TARGET}")
  list(TRANSFORM CEF_COMPILER_FLAGS REPLACE "^-mmacosx-version-min=.*$" "-mmacosx-version-min=${suitecut_macos_minimum}")
  set(CEF_TARGET_SDK "${suitecut_macos_minimum}")
  set(CMAKE_OSX_DEPLOYMENT_TARGET "${suitecut_macos_minimum}")
endif()
find_package(OpenSSL 3 REQUIRED COMPONENTS Crypto)
# Compiled-in source paths (__FILE__, std::source_location) name files from
# the repository, CEF and libyuv roots, never the build machine's folders.
get_filename_component(suitecut_repository "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
add_compile_options("-ffile-prefix-map=${suitecut_repository}/=" "-ffile-prefix-map=${CEF_ROOT}=cef"
                    "-ffile-prefix-map=${LIBYUV_ROOT}=libyuv")
add_subdirectory("${CEF_LIBCEF_DLL_WRAPPER_PATH}" libcef_dll_wrapper)
if(NOT IS_ABSOLUTE "${LIBYUV_ROOT}")
  message(FATAL_ERROR "Pass -DLIBYUV_ROOT=/absolute/path/to/the/pinned/libyuv/source")
endif()
set(LIBYUV_DISABLE_JPEG ON CACHE BOOL "Only raw pixel conversion is needed" FORCE)
add_subdirectory("${LIBYUV_ROOT}" libyuv EXCLUDE_FROM_ALL)
# libyuv's directory-local includes do not reach our media consumers. Export
# its public headers so helper and standalone recorder/publisher checks agree.
target_include_directories(yuv INTERFACE "$<BUILD_INTERFACE:${LIBYUV_ROOT}/include>")
set(CMAKE_CXX_STANDARD 20)
add_library(suitecut-har-cookie-expiry-policy STATIC har/har_cookie_expiry.cc)
SET_LIBRARY_TARGET_PROPERTIES(suitecut-har-cookie-expiry-policy)
target_compile_features(suitecut-har-cookie-expiry-policy PRIVATE cxx_std_20)
enable_testing()
include(cmake/Tests.cmake)
foreach(credential_check IN ITEMS crypto store)
  add_executable(suitecut-credential-${credential_check}-test credentials/credential_${credential_check}_test.cc credentials/credential_crypto.cc)
  target_link_libraries(suitecut-credential-${credential_check}-test OpenSSL::Crypto)
  add_test(NAME native-credential-${credential_check} COMMAND suitecut-credential-${credential_check}-test)
endforeach()
option(SUITECUT_SANITIZERS "Instrument the native embedder with address/undefined sanitizers" OFF)
option(SUITECUT_CEF_CONTROL "Build a minimal Linux CEF initialization diagnostic" OFF)
option(SUITECUT_ACCELERATED_PAINT_PROBE "Build a Linux probe of CEF off-screen shared-texture paint" OFF)
if(SUITECUT_SANITIZERS)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()
add_executable(suitecut-control-test tests/control_test.cc)
suitecut_check(action-outcome CXX20 ASSERTS STRICT SOURCES work/action_outcome_test.cc)
suitecut_check(action-requests CXX20 ASSERTS STRICT SOURCES work/action_requests_test.cc)
suitecut_check(control-schedule-fuzz CXX20 ASSERTS STRICT SOURCES tests/control_schedule_fuzz_test.cc ARGS 10000)
suitecut_check(frame-ownership CXX20 ASSERTS STRICT SOURCES "${suitecut_repository}/model-checking/frames/frame_ownership_test.cc"
  ARGS "${suitecut_repository}/model-checking/frames/recordings" "${suitecut_repository}/model-checking/frames/SPEC.md")
find_package(Threads REQUIRED)
add_executable(suitecut-native-memory-diagnostics-test observability/native_memory_diagnostics_test.cc)
target_compile_features(suitecut-native-memory-diagnostics-test PRIVATE cxx_std_20)
target_compile_options(suitecut-native-memory-diagnostics-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(suitecut-native-memory-diagnostics-test PRIVATE Threads::Threads)
add_test(NAME native-memory-diagnostics COMMAND suitecut-native-memory-diagnostics-test)
suitecut_check(memory-boundary-fuzz CXX20 ASSERTS STRICT SOURCES tests/memory_boundary_fuzz_test.cc ARGS 10000)
add_executable(suitecut-har-multipart-test har/har_multipart_test.cc)
add_test(NAME native-har-multipart COMMAND suitecut-har-multipart-test)
suitecut_check(shutdown-fence CXX20 ASSERTS STRICT SOURCES work/shutdown_fence_test.cc)
add_executable(suitecut-audio-failure-test media/audio_failure_test.cc)
target_include_directories(suitecut-audio-failure-test SYSTEM PRIVATE "${CEF_ROOT}")
target_compile_options(suitecut-audio-failure-test PRIVATE -UNDEBUG -fexceptions)
suitecut_link_cef_test(suitecut-audio-failure-test)
add_test(NAME native-audio-failure COMMAND suitecut-audio-failure-test)
target_link_libraries(suitecut-control-test Threads::Threads)
add_test(NAME native-control COMMAND suitecut-control-test)
suitecut_check(network-publication-results ASSERTS SOURCES network/network_publication_results_test.cc)
suitecut_check(context-authentication-controls SOURCES context/context_authentication_controls_test.cc LIBS Threads::Threads)
add_executable(suitecut-network-fatal-teardown-test network/network_fatal_teardown_test.cc)
add_test(NAME native-network-fatal-teardown COMMAND suitecut-network-fatal-teardown-test)
add_executable(suitecut-broker-dispatch-queue-test work/broker_dispatch_queue_test.cc)
add_test(NAME native-broker-dispatch-queue COMMAND suitecut-broker-dispatch-queue-test)
add_executable(suitecut-query-realms-test dom/query_realms_test.cc)
add_test(NAME native-query-realms COMMAND suitecut-query-realms-test)
add_executable(suitecut-console-journal-test observability/console_journal_test.cc)
add_test(NAME native-console-journal COMMAND suitecut-console-journal-test)
add_executable(suitecut-console-array-preview-test observability/console_array_preview_test.cc)
add_test(NAME native-console-array-preview COMMAND suitecut-console-array-preview-test)
add_executable(suitecut-init-scripts-test init/init_scripts_test.cc)
add_test(NAME native-init-scripts COMMAND suitecut-init-scripts-test)
add_executable(suitecut-network-glob-test network/network_glob_test.cc)
add_test(NAME native-network-glob COMMAND suitecut-network-glob-test)
suitecut_check(route-registry SOURCES network/route_registry_test.cc ARGS 100000)
suitecut_check(route-registration-order CXX20 STRICT SOURCES network/route_registration_order_test.cc)
suitecut_check(route-matcher-selections CXX20 STRICT SOURCES network/route_matcher_selections_test.cc)
add_executable(suitecut-context-routes-test context/context_routes_test.cc)
add_test(NAME native-context-routes COMMAND suitecut-context-routes-test)
add_executable(suitecut-form-controls-test input/form_controls_test.cc)
add_test(NAME native-form-controls COMMAND suitecut-form-controls-test)
add_executable(suitecut-touch-controls-test input/touch_controls_test.cc)
add_test(NAME native-touch-controls COMMAND suitecut-touch-controls-test)
add_executable(suitecut-context-network-policy-test context/context_network_policy_test.cc)
add_test(NAME native-context-network-policy COMMAND suitecut-context-network-policy-test)
add_executable(suitecut-profile-lock-test app/profile_lock_test.cc)
add_test(NAME native-profile-lock COMMAND suitecut-profile-lock-test)
add_executable(suitecut-frame-rate-test media/frame_rate_test.cc)
add_test(NAME native-frame-rate COMMAND suitecut-frame-rate-test)
add_executable(suitecut-context-worker-cursor-test context/context_worker_cursor_test.cc)
add_test(NAME native-context-worker-cursor COMMAND suitecut-context-worker-cursor-test)
add_executable(suitecut-context-worker-close-waits-test context/context_worker_close_waits_test.cc)
add_test(NAME native-context-worker-close-waits COMMAND suitecut-context-worker-close-waits-test)
add_executable(suitecut-audio-clock-test media/audio_clock_test.cc)
add_test(NAME native-audio-clock COMMAND suitecut-audio-clock-test)
suitecut_check(capture-clock CXX20 SOURCES media/capture_clock_test.cc)
add_executable(suitecut-pixel-test media/pixel_test.cc)
target_include_directories(suitecut-pixel-test PRIVATE "${LIBYUV_ROOT}/include")
target_link_libraries(suitecut-pixel-test yuv)
add_test(NAME native-pixel-conversion COMMAND suitecut-pixel-test)
add_executable(suitecut-capture-canvas-test media/capture_canvas_test.cc)
target_include_directories(suitecut-capture-canvas-test PRIVATE "${LIBYUV_ROOT}/include")
target_link_libraries(suitecut-capture-canvas-test yuv)
add_test(NAME native-capture-canvas COMMAND suitecut-capture-canvas-test)

if(APPLE)
  # Linux and Windows link CEF as libcef_lib. Here CEF is a framework loaded at
  # run time, so tests that name libcef_lib load it before main instead.
  add_library(libcef_lib INTERFACE)
  target_sources(libcef_lib INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/tests/support/cef_library_autoload.cc")
  target_include_directories(libcef_lib SYSTEM INTERFACE "${CEF_ROOT}")
  target_compile_definitions(libcef_lib INTERFACE
    SUITECUT_TEST_CEF_LIBRARY="${CEF_ROOT}/Release/Chromium Embedded Framework.framework/Chromium Embedded Framework")
  add_executable(suitecut-browser MACOSX_BUNDLE artifacts/screenshot_compare.cc artifacts/screenshot_artifact_files.cc artifacts/screenshot_inputs.cc artifacts/screenshot_pixels.cc artifacts/screenshot_png_codec.cc har/har_files.cc har/har_recording.cc har/har_replay_files.cc trace/trace_archive.cc context/context_workers.cc credentials/credential_controls.cc credentials/credential_crypto.cc context/context_controls.cc context/context_geolocation_fallback.cc http/cookie_controls.cc app/utility_browser.cc storage/storage_controls.cc artifacts/download_controls.cc media/media_pipeline.cc media/recording_controls.cc media/context_video.cc media/stream_pipeline.cc media/streaming_controls.cc app/main_mac.mm)
  add_library(suitecut-mac-capture STATIC media/mac_capture.mm media/mac_encoder.mm media/surface_output.mm)
  target_link_libraries(suitecut-mac-capture PUBLIC "-framework Foundation" "-framework IOSurface" "-framework Metal" "-framework CoreGraphics" "-framework CoreVideo" "-framework CoreMedia" "-framework VideoToolbox")
  target_link_libraries(suitecut-browser suitecut-mac-capture)
  set_source_files_properties(media/mac_capture.mm media/mac_encoder.mm media/surface_output.mm media/mac_capture_test.mm media/mac_encoder_test.mm media/surface_output_test.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
  add_executable(suitecut-mac-capture-test media/mac_capture_test.mm)
  target_compile_options(suitecut-mac-capture-test PRIVATE -UNDEBUG)
  target_link_libraries(suitecut-mac-capture-test suitecut-mac-capture)
  add_test(NAME native-mac-capture COMMAND suitecut-mac-capture-test)
  add_executable(suitecut-surface-output-test media/surface_output_test.mm)
  target_compile_options(suitecut-surface-output-test PRIVATE -UNDEBUG)
  target_link_libraries(suitecut-surface-output-test suitecut-mac-capture)
  add_test(NAME native-surface-output COMMAND suitecut-surface-output-test)
  add_executable(suitecut-mac-encoder-test media/mac_encoder_test.mm)
  target_compile_options(suitecut-mac-encoder-test PRIVATE -UNDEBUG)
  target_link_libraries(suitecut-mac-encoder-test suitecut-mac-capture)
  add_test(NAME native-mac-encoder COMMAND suitecut-mac-encoder-test "${CMAKE_BINARY_DIR}/mac-native-encoder-proof/alternating.h264")
  # Chrome window mode shows the app in the Dock, Cmd+Tab and the menu bar.
  # macOS 26 draws an icns-only app small on a plain plate, so Assets.car
  # carries the Icon Composer icon (resources/SuiteCut.icon), compiled with
  #   xcrun actool SuiteCut.icon --compile . --platform macosx
  #     --minimum-deployment-target 11.0 --app-icon SuiteCut
  #     --output-partial-info-plist /dev/null
  # Older macOS uses SuiteCut.icns, drawn from suitecut-icon.svg.
  set(suitecut_icon "${CMAKE_CURRENT_SOURCE_DIR}/resources/SuiteCut.icns" "${CMAKE_CURRENT_SOURCE_DIR}/resources/Assets.car")
  target_sources(suitecut-browser PRIVATE ${suitecut_icon})
  set_source_files_properties(${suitecut_icon} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
  # The app reports suitecut's version in Finder and About. The client's
  # project() line is the one place it is set.
  set(suitecut_client_lists "${CMAKE_CURRENT_SOURCE_DIR}/../client/CMakeLists.txt")
  file(STRINGS "${suitecut_client_lists}" suitecut_project_line REGEX "^project\\(SuiteCutClient VERSION ")
  if(NOT suitecut_project_line MATCHES "VERSION ([0-9]+\\.[0-9]+\\.[0-9]+)")
    message(FATAL_ERROR "Cannot read suitecut's version from ${suitecut_client_lists}")
  endif()
  set(suitecut_version "${CMAKE_MATCH_1}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${suitecut_client_lists}")
  set_target_properties(suitecut-browser PROPERTIES MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/app/Info.plist.in" MACOSX_BUNDLE_BUNDLE_NAME "SuiteCut" MACOSX_BUNDLE_ICON_FILE "SuiteCut"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${suitecut_version}" MACOSX_BUNDLE_BUNDLE_VERSION "${suitecut_version}")
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-browser)
  target_link_libraries(suitecut-browser libcef_dll_wrapper ${CEF_STANDARD_LIBS})
  # Every process links the CEF framework at launch, as Chrome and Electron link theirs, instead
  # of only opening it with dlopen (CefScopedLibraryLoader still runs and finds it loaded).
  # macOS applies a launch-linked image's pointer fixups in the kernel as pages are read in, so
  # its 12.5 MB __DATA_CONST stays clean and is shared by every process; an image opened with
  # dlopen has dyld rewrite every page of it, 12.4 MB of private memory in each process: about
  # 100 MB with no page open, 600 MB with eight busy sites.
  set(suitecut_cef_framework "${CEF_ROOT}/Release/Chromium Embedded Framework.framework/Chromium Embedded Framework")
  set(suitecut_cef_install_name "@executable_path/../Frameworks/Chromium Embedded Framework.framework/Chromium Embedded Framework")
  target_link_libraries(suitecut-browser "${suitecut_cef_framework}")
  # CEF requires a helper app for each subprocess role, including the renderer sandbox.
  foreach(entry ${CEF_HELPER_APP_SUFFIXES})
    string(REPLACE ":" ";" parts "${entry}")
    list(GET parts 0 name_suffix)
    list(GET parts 1 target_suffix)
    set(helper "suitecut-helper${target_suffix}")
    set(helper_name "suitecut-browser Helper${name_suffix}")
    add_executable(${helper} MACOSX_BUNDLE app/helper_mac.cc)
    SET_EXECUTABLE_TARGET_PROPERTIES(${helper})
    target_link_libraries(${helper} libcef_dll_wrapper ${CEF_STANDARD_LIBS} "${suitecut_cef_framework}")
    # A helper sits three directories below the framework the main executable finds at
    # ../Frameworks. The framework is mapped before the sandbox starts, as in Chrome's helpers.
    add_custom_command(TARGET ${helper} POST_BUILD
      COMMAND install_name_tool -change "${suitecut_cef_install_name}"
        "@executable_path/../../../Chromium Embedded Framework.framework/Chromium Embedded Framework"
        "$<TARGET_FILE:${helper}>"
      COMMAND codesign --force --sign - "$<TARGET_FILE:${helper}>"
      VERBATIM)
    set_target_properties(${helper} PROPERTIES OUTPUT_NAME "${helper_name}" MACOSX_BUNDLE_BUNDLE_NAME "${helper_name}" MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/app/Info.plist.in" RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/suitecut-browser.app/Contents/Frameworks")
    add_dependencies(suitecut-browser ${helper})
  endforeach()
  add_custom_command(TARGET suitecut-browser POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CEF_ROOT}/Release/Chromium Embedded Framework.framework" "$<TARGET_BUNDLE_DIR:suitecut-browser>/Contents/Frameworks/Chromium Embedded Framework.framework"
    COMMAND ${CMAKE_COMMAND} -E copy "${CEF_ROOT}/LICENSE.txt" "$<TARGET_BUNDLE_DIR:suitecut-browser>/Contents/Resources/CEF-LICENSE.txt"
    COMMAND ${CMAKE_COMMAND} -E copy "${CEF_ROOT}/CREDITS.html" "$<TARGET_BUNDLE_DIR:suitecut-browser>/Contents/Resources/CEF-CREDITS.html")
else()
  # The SDK uses forward declarations for X11; its runtime library is sufficient
  # for this windowless embedder, including hosts without development symlinks.
  find_library(SUITECUT_X11_LIBRARY NAMES X11 libX11.so.6 REQUIRED)
  list(REMOVE_ITEM CEF_STANDARD_LIBS X11)
  list(APPEND CEF_STANDARD_LIBS "${SUITECUT_X11_LIBRARY}")
  add_executable(suitecut-browser artifacts/screenshot_compare.cc artifacts/screenshot_artifact_files.cc artifacts/screenshot_inputs.cc artifacts/screenshot_pixels.cc artifacts/screenshot_png_codec.cc har/har_files.cc har/har_recording.cc har/har_replay_files.cc trace/trace_archive.cc context/context_workers.cc credentials/credential_controls.cc credentials/credential_crypto.cc context/context_controls.cc context/context_geolocation_fallback.cc http/cookie_controls.cc app/utility_browser.cc storage/storage_controls.cc artifacts/download_controls.cc media/media_pipeline.cc media/recording_controls.cc media/context_video.cc media/stream_pipeline.cc media/streaming_controls.cc app/main_linux.cc)
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-browser)
  ADD_LOGICAL_TARGET("libcef_lib" "${CEF_LIB_DEBUG}" "${CEF_LIB_RELEASE}")
  foreach(credential_check IN ITEMS page controls snapshot_owner)
    add_executable(suitecut-credential-${credential_check}-test credentials/credential_${credential_check}_test.cc credentials/credential_controls.cc credentials/credential_crypto.cc)
    SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-credential-${credential_check}-test)
    target_include_directories(suitecut-credential-${credential_check}-test SYSTEM PRIVATE "${CEF_ROOT}")
    target_link_libraries(suitecut-credential-${credential_check}-test libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS} OpenSSL::Crypto)
    set_target_properties(suitecut-credential-${credential_check}-test PROPERTIES BUILD_RPATH "$ORIGIN")
    add_test(NAME native-credential-${credential_check} COMMAND suitecut-credential-${credential_check}-test)
  endforeach()
  add_executable(suitecut-artifact-control-test artifacts/artifact_control_test.cc)
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-artifact-control-test)
  target_compile_options(suitecut-artifact-control-test PRIVATE -fexceptions)
  target_include_directories(suitecut-artifact-control-test SYSTEM PRIVATE "${CEF_ROOT}")
  target_link_libraries(suitecut-artifact-control-test libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS})
  set_target_properties(suitecut-artifact-control-test PROPERTIES BUILD_RPATH "$ORIGIN")
  add_test(NAME native-artifact-control COMMAND suitecut-artifact-control-test 1000)
  add_executable(suitecut-page-before-unload-test lifecycle/page_before_unload_test.cc)
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-page-before-unload-test)
  target_include_directories(suitecut-page-before-unload-test SYSTEM PRIVATE "${CEF_ROOT}")
  target_link_libraries(suitecut-page-before-unload-test libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS})
  set_target_properties(suitecut-page-before-unload-test PROPERTIES BUILD_RPATH "$ORIGIN")
  add_test(NAME native-page-before-unload COMMAND suitecut-page-before-unload-test)
  add_executable(suitecut-person-prompts-test input/person_prompts_test.cc)
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-person-prompts-test)
  target_include_directories(suitecut-person-prompts-test SYSTEM PRIVATE "${CEF_ROOT}")
  target_link_libraries(suitecut-person-prompts-test libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS})
  set_target_properties(suitecut-person-prompts-test PROPERTIES BUILD_RPATH "$ORIGIN")
  add_test(NAME native-person-prompts COMMAND suitecut-person-prompts-test)
  add_executable(suitecut-worker-control-test workers/worker_control_test.cc)
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-worker-control-test)
  target_include_directories(suitecut-worker-control-test SYSTEM PRIVATE "${CEF_ROOT}")
  target_link_libraries(suitecut-worker-control-test libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS})
  set_target_properties(suitecut-worker-control-test PROPERTIES BUILD_RPATH "$ORIGIN")
  add_test(NAME native-worker-control COMMAND suitecut-worker-control-test)
  add_executable(suitecut-worker-console-control-test observability/worker_console_control_test.cc)
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-worker-console-control-test)
  target_include_directories(suitecut-worker-console-control-test SYSTEM PRIVATE "${CEF_ROOT}")
  target_link_libraries(suitecut-worker-console-control-test libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS})
  set_target_properties(suitecut-worker-console-control-test PROPERTIES BUILD_RPATH "$ORIGIN")
  add_test(NAME native-worker-console-control COMMAND suitecut-worker-console-control-test)
  add_executable(suitecut-context-worker-console-reference-test observability/worker_console_control_test.cc)
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-context-worker-console-reference-test)
  target_compile_definitions(suitecut-context-worker-console-reference-test PRIVATE SUITECUT_CONTEXT_WORKER_CONSOLE_REFERENCE_TEST)
  target_include_directories(suitecut-context-worker-console-reference-test SYSTEM PRIVATE "${CEF_ROOT}")
  target_link_libraries(suitecut-context-worker-console-reference-test libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS})
  set_target_properties(suitecut-context-worker-console-reference-test PROPERTIES BUILD_RPATH "$ORIGIN")
  add_test(NAME native-context-worker-console-reference COMMAND suitecut-context-worker-console-reference-test)
  add_executable(suitecut-context-console-control-test context/context_console_control_test.cc)
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-context-console-control-test)
  target_include_directories(suitecut-context-console-control-test SYSTEM PRIVATE "${CEF_ROOT}")
  target_link_libraries(suitecut-context-console-control-test libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS})
  set_target_properties(suitecut-context-console-control-test PROPERTIES BUILD_RPATH "$ORIGIN")
  add_test(NAME native-context-console-control COMMAND suitecut-context-console-control-test)
  add_executable(suitecut-artifact-document-control-test artifacts/artifact_document_control_test.cc)
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-artifact-document-control-test)
  target_compile_options(suitecut-artifact-document-control-test PRIVATE -fexceptions)
  target_include_directories(suitecut-artifact-document-control-test SYSTEM PRIVATE "${CEF_ROOT}")
  target_link_libraries(suitecut-artifact-document-control-test libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS})
  set_target_properties(suitecut-artifact-document-control-test PROPERTIES BUILD_RPATH "$ORIGIN")
  add_test(NAME native-artifact-documents COMMAND suitecut-artifact-document-control-test)
  add_executable(suitecut-ax-forest-test dom/ax_forest_test.cc)
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-ax-forest-test)
  target_include_directories(suitecut-ax-forest-test SYSTEM PRIVATE "${CEF_ROOT}")
  target_link_libraries(suitecut-ax-forest-test libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS})
  set_target_properties(suitecut-ax-forest-test PROPERTIES BUILD_RPATH "$ORIGIN")
  add_test(NAME native-ax-forest COMMAND suitecut-ax-forest-test)
  add_executable(suitecut-network-ownership-test network/network_ownership_test.cc)
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-network-ownership-test)
  target_include_directories(suitecut-network-ownership-test SYSTEM PRIVATE "${CEF_ROOT}")
  target_link_libraries(suitecut-network-ownership-test libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS})
  set_target_properties(suitecut-network-ownership-test PROPERTIES BUILD_RPATH "$ORIGIN")
  add_test(NAME native-network-ownership COMMAND suitecut-network-ownership-test)
  add_executable(suitecut-network-order-test "${suitecut_repository}/model-checking/network/network_order_test.cc")
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-network-order-test)
  target_compile_options(suitecut-network-order-test PRIVATE -UNDEBUG)
  target_include_directories(suitecut-network-order-test SYSTEM PRIVATE "${CEF_ROOT}")
  target_link_libraries(suitecut-network-order-test libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS} OpenSSL::Crypto)
  set_target_properties(suitecut-network-order-test PROPERTIES BUILD_RPATH "$ORIGIN")
  add_test(NAME native-network-order COMMAND suitecut-network-order-test
    "${suitecut_repository}/model-checking/network/recordings" "${suitecut_repository}/model-checking/network/SPEC.md")
  foreach(native_check IN ITEMS cookie-filter har-pages har-metadata har-response-provenance har-cookies har-cookie-expiry har-response-bytes har-byte-source har-post-mime context-har-routes context-har-routing response-body-reads response-streams private-response-session request-body-reads network-post-preparation network-post-controls network-post-routes har-post-receipt har-capture har-replay network-archives context-network-headers network-headers-merge context-settings network-authentication network-authentication-configuration network-fallback network-metadata network-response-details network-redirect-headers network-request-extra-order network-response-extras network-response-extra-order network-response-extra-handoff network-post-data network-body-controls network-body-publication network-body-transfers network-body-integration network-route-removals network-route-matchers network-worker-handoff network-session-handoff network-preflight-scope network-preflights network-preflight-routing network-preflight-parent-policy context-network-controls context-worker-network context-worker-network-nonce context-route-owners context-network-cursor context-worker-event-cursor devtools-utf16 visibility-snapshot-reply page-error-controls element-state-controls selector-wait-controls handle-disposal-controls frame-element-controls query-selection-controls query-transfer-metadata owner-frame-controls owner-frame-document frame-metadata owner-frame-origin network-har-chronology network-har-reentrancy)
    string(REPLACE "-" "_" native_check_source "${native_check}")
    suitecut_engine_source(native_check_file ${native_check_source}_test.cc)
    add_executable(suitecut-${native_check}-test ${native_check_file})
    SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-${native_check}-test)
    target_compile_options(suitecut-${native_check}-test PRIVATE -UNDEBUG)
    if(native_check STREQUAL "context-har-routes")
      target_compile_options(suitecut-${native_check}-test PRIVATE -fexceptions)
    endif()
    target_include_directories(suitecut-${native_check}-test SYSTEM PRIVATE "${CEF_ROOT}")
    target_link_libraries(suitecut-${native_check}-test libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS} OpenSSL::Crypto)
    if(native_check MATCHES "^(har-capture|har-cookie-expiry|har-cookies|har-metadata|har-post-mime|har-post-receipt|har-response-bytes|network-archives)$")
      target_link_libraries(suitecut-${native_check}-test suitecut-har-cookie-expiry-policy)
    endif()
    set_target_properties(suitecut-${native_check}-test PROPERTIES BUILD_RPATH "$ORIGIN")
    add_test(NAME native-${native_check} COMMAND suitecut-${native_check}-test)
  endforeach()
  foreach(native_har IN ITEMS files members recording replay-files routing)
    string(REPLACE "-" "_" native_har_source "${native_har}")
    set(native_har_sources har/har_${native_har_source}_test.cc)
    if(NOT native_har STREQUAL "routing")
      list(APPEND native_har_sources har/har_files.cc trace/trace_archive.cc)
    endif()
    if(native_har STREQUAL "recording")
      list(APPEND native_har_sources har/har_recording.cc)
    elseif(native_har STREQUAL "replay-files")
      list(APPEND native_har_sources har/har_replay_files.cc)
    endif()
    add_executable(suitecut-har-${native_har}-test ${native_har_sources})
    SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-har-${native_har}-test)
    target_compile_options(suitecut-har-${native_har}-test PRIVATE -UNDEBUG -fexceptions)
    target_include_directories(suitecut-har-${native_har}-test SYSTEM PRIVATE "${CEF_ROOT}")
    target_link_libraries(suitecut-har-${native_har}-test libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS} OpenSSL::Crypto)
    if(native_har STREQUAL "recording")
      target_link_libraries(suitecut-har-${native_har}-test suitecut-har-cookie-expiry-policy)
    endif()
    set_target_properties(suitecut-har-${native_har}-test PROPERTIES BUILD_RPATH "$ORIGIN")
    add_test(NAME native-har-${native_har} COMMAND suitecut-har-${native_har}-test)
  endforeach()
  target_link_libraries(suitecut-browser libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS})
  if(SUITECUT_CEF_CONTROL)
    add_executable(suitecut-cef-control app/cef_control.cc)
    SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-cef-control)
    target_include_directories(suitecut-cef-control SYSTEM PRIVATE "${CEF_ROOT}")
    target_link_libraries(suitecut-cef-control libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS})
    set_target_properties(suitecut-cef-control PROPERTIES BUILD_RPATH "$ORIGIN")
  endif()
  if(SUITECUT_ACCELERATED_PAINT_PROBE)
    add_executable(suitecut-accelerated-paint-probe app/accelerated_paint_probe.cc)
    SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-accelerated-paint-probe)
    target_include_directories(suitecut-accelerated-paint-probe SYSTEM PRIVATE "${CEF_ROOT}")
    target_link_libraries(suitecut-accelerated-paint-probe libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS})
    set_target_properties(suitecut-accelerated-paint-probe PROPERTIES BUILD_RPATH "$ORIGIN")
  endif()
  set_target_properties(suitecut-browser PROPERTIES BUILD_RPATH "$ORIGIN")
  add_custom_command(TARGET suitecut-browser POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CEF_ROOT}/Release" "$<TARGET_FILE_DIR:suitecut-browser>"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CEF_ROOT}/Resources" "$<TARGET_FILE_DIR:suitecut-browser>"
    COMMAND ${CMAKE_COMMAND} -E copy "${CEF_ROOT}/LICENSE.txt" "$<TARGET_FILE_DIR:suitecut-browser>/CEF-LICENSE.txt"
    COMMAND ${CMAKE_COMMAND} -E copy "${CEF_ROOT}/CREDITS.html" "$<TARGET_FILE_DIR:suitecut-browser>/CEF-CREDITS.html")
endif()
add_executable(suitecut-browser-profiles-test app/browser_profiles_test.cc)
SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-browser-profiles-test)
target_compile_options(suitecut-browser-profiles-test PRIVATE -UNDEBUG)
target_include_directories(suitecut-browser-profiles-test SYSTEM PRIVATE "${CEF_ROOT}")
target_link_libraries(suitecut-browser-profiles-test libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS})
add_test(NAME native-browser-profiles COMMAND suitecut-browser-profiles-test)
target_include_directories(suitecut-browser SYSTEM PRIVATE "${CEF_ROOT}")
include(cmake/RuntimeModules.cmake)
if(NOT Python3_Interpreter_FOUND)
  find_package(Python3 QUIET COMPONENTS Interpreter)
endif()
if(Python3_Interpreter_FOUND)
  add_test(NAME native-network-planted-bugs COMMAND "${Python3_EXECUTABLE}"
    "${suitecut_repository}/model-checking/network/plant_bugs.py" --check)
  add_test(NAME native-runtime-layout COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/check-layout.py")
  add_test(NAME native-runtime-layout-negative-controls COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/architecture/test_layout.py")
  set_tests_properties(native-runtime-layout native-runtime-layout-negative-controls PROPERTIES
    TIMEOUT 30 LABELS "native;architecture")
  # Checks the checker, not the runtime: CI skips the local-only label.
  set_property(TEST native-runtime-layout-negative-controls APPEND PROPERTY LABELS local-only)
endif()

# Actual protocol-owned main-realm dispatch factories and lifecycle receipts.
target_sources(suitecut-browser PRIVATE work/pristine_dispatch_factories.cc)
suitecut_check(pristine-dispatch-factories CEF CXX20 ASSERTS SOURCES work/pristine_dispatch_factories_test.cc work/pristine_dispatch_factories.cc)

# Bounded authoritative FunctionLocation receipt parsing, never URL inference.

suitecut_check(pristine-child-creation CXX20 ASSERTS STRICT SOURCES work/pristine_child_creation_test.cc)

suitecut_check(renderer-script-sources CXX20 ASSERTS STRICT SOURCES app/renderer_script_sources_test.cc)

suitecut_check(init-snapshot-scheme CEF CXX20 ASSERTS SOURCES init/init_snapshot_scheme_test.cc)

add_executable(suitecut-drag-completions-test input/drag_completions_test.cc)
SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-drag-completions-test)
target_compile_features(suitecut-drag-completions-test PRIVATE cxx_std_20)
target_compile_options(suitecut-drag-completions-test PRIVATE -UNDEBUG -fexceptions)
add_test(NAME native-drag-completions COMMAND suitecut-drag-completions-test)

suitecut_check(drag-controller CEF CXX20 ASSERTS EXCEPTIONS SOURCES input/drag_controller_test.cc)
suitecut_check(widget-mouse-controls CEF CXX20 ASSERTS SOURCES input/widget_mouse_controls_test.cc)

target_include_directories(suitecut-browser PRIVATE "${LIBYUV_ROOT}/include")
target_link_libraries(suitecut-browser yuv OpenSSL::Crypto)
target_link_libraries(suitecut-browser suitecut-har-cookie-expiry-policy)
if(APPLE)
  add_custom_command(TARGET suitecut-browser POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy "${LIBYUV_ROOT}/LICENSE" "$<TARGET_BUNDLE_DIR:suitecut-browser>/Contents/Resources/libyuv-LICENSE.txt"
    # Seal the bundle only after all runtime resources have been installed.
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/sign-native-macos.py" --app "$<TARGET_BUNDLE_DIR:suitecut-browser>")
else()
  add_custom_command(TARGET suitecut-browser POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy "${LIBYUV_ROOT}/LICENSE" "$<TARGET_FILE_DIR:suitecut-browser>/libyuv-LICENSE.txt")
endif()

# Only the owned embedder uses exceptions for filesystem staging boundaries.
target_compile_options(suitecut-browser PRIVATE -fexceptions)

add_executable(suitecut-download-files-test artifacts/download_files_test.cc)
target_compile_features(suitecut-download-files-test PRIVATE cxx_std_20)
target_link_libraries(suitecut-download-files-test Threads::Threads)
add_test(NAME native-download-files COMMAND suitecut-download-files-test)

add_executable(suitecut-download-navigation-test artifacts/download_navigation_test.cc)
target_compile_features(suitecut-download-navigation-test PRIVATE cxx_std_20)
target_link_libraries(suitecut-download-navigation-test Threads::Threads)
add_test(NAME native-download-navigation COMMAND suitecut-download-navigation-test)

suitecut_check(storage-utf16 CXX20 SOURCES storage/storage_utf16_test.cc)


suitecut_check(route-callback-leases CXX20 SOURCES network/route_callback_leases_test.cc)
suitecut_check(page-route-callback-selection CXX20 SOURCES network/page_route_callback_selection_test.cc)
suitecut_check(page-route-removals CXX20 STRICT SOURCES network/page_route_removals_test.cc)
suitecut_check(route-callback-waits CXX20 SOURCES network/route_callback_waits_test.cc)
suitecut_check(context-route-waits CXX20 SOURCES context/context_route_waits_test.cc)

# Recording orchestration lives in the binary; core tests use actual FFmpeg.
add_executable(suitecut-media-pipeline-test media/media_pipeline_test.cc media/media_pipeline.cc)
add_executable(suitecut-recording-controls-test media/recording_controls_test.cc media/recording_controls.cc media/media_pipeline.cc)
if(APPLE)
  add_library(suitecut-media-activity STATIC media/media_activity_mac.mm)
  target_link_libraries(suitecut-media-activity PUBLIC "-framework Foundation")
  target_link_libraries(suitecut-browser suitecut-media-activity)
  add_library(suitecut-layer-window STATIC app/layer_window_mac.mm media/audio_monitor_mac.mm)
  set_source_files_properties(app/layer_window_mac.mm media/audio_monitor_mac.mm PROPERTIES COMPILE_FLAGS "-fobjc-arc")
  target_link_libraries(suitecut-layer-window PUBLIC "-framework AppKit" "-framework QuartzCore" "-framework IOSurface" "-framework AudioToolbox")
  target_link_libraries(suitecut-browser suitecut-layer-window)
  # CoreLocation answers whether macOS denies location (geolocation fallback).
  target_sources(suitecut-browser PRIVATE context/system_location_mac.mm)
  target_link_libraries(suitecut-browser "-framework CoreLocation")
  target_link_libraries(suitecut-media-pipeline-test PRIVATE suitecut-media-activity suitecut-mac-capture)
  target_link_libraries(suitecut-recording-controls-test PRIVATE suitecut-media-activity suitecut-mac-capture)
endif()
foreach(media_check IN ITEMS suitecut-media-pipeline-test suitecut-recording-controls-test)
  target_compile_features(${media_check} PRIVATE cxx_std_20)
  target_compile_options(${media_check} PRIVATE -Wall -Wextra -Werror -UNDEBUG)
  target_link_libraries(${media_check} PRIVATE Threads::Threads yuv)
endforeach()
# Automatic context video uses the native recorder and engine-owned file work.
add_executable(suitecut-context-video-test media/context_video_test.cc media/context_video.cc media/media_pipeline.cc)
SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-context-video-test)
target_compile_features(suitecut-context-video-test PRIVATE cxx_std_20)
target_compile_options(suitecut-context-video-test PRIVATE -UNDEBUG -fexceptions)
target_include_directories(suitecut-context-video-test SYSTEM PRIVATE "${CEF_ROOT}")
target_link_libraries(suitecut-context-video-test yuv libcef_dll_wrapper ${CEF_STANDARD_LIBS} Threads::Threads)
if(APPLE)
  target_link_libraries(suitecut-context-video-test suitecut-media-activity suitecut-mac-capture)
  target_compile_definitions(suitecut-context-video-test PRIVATE
    SUITECUT_TEST_CEF_LIBRARY="${CEF_ROOT}/Release/Chromium Embedded Framework.framework/Chromium Embedded Framework")
else()
  target_link_libraries(suitecut-context-video-test libcef_lib)
endif()
set_target_properties(suitecut-context-video-test PROPERTIES BUILD_RPATH "$ORIGIN")
add_test(NAME native-context-video COMMAND suitecut-context-video-test "${CMAKE_BINARY_DIR}/context-video-proof")
set_tests_properties(native-context-video PROPERTIES TIMEOUT 120)
if(APPLE)
  find_program(SUITECUT_TEST_FFMPEG ffmpeg)
  if(SUITECUT_TEST_FFMPEG)
    add_test(NAME native-media-pipeline COMMAND suitecut-media-pipeline-test "${SUITECUT_TEST_FFMPEG}" "${CMAKE_BINARY_DIR}/media-pipeline-proof-macos")
    add_test(NAME native-recording-controls COMMAND suitecut-recording-controls-test "${SUITECUT_TEST_FFMPEG}" "${CMAKE_BINARY_DIR}/recording-controls-proof-macos")
    add_test(NAME native-recording-automatic-fast-close COMMAND suitecut-recording-controls-test "${SUITECUT_TEST_FFMPEG}" "${CMAKE_BINARY_DIR}/recording-automatic-fast-close-proof-macos" automatic-fast-close)
    set_tests_properties(native-media-pipeline native-recording-controls native-recording-automatic-fast-close PROPERTIES TIMEOUT 120)
    # Real-time media checks: CI skips the local-only label (docs/ci.md).
    set_property(TEST native-media-pipeline native-recording-controls native-recording-automatic-fast-close
      APPEND PROPERTY LABELS local-only)
  endif()
endif()

if(APPLE)
  add_executable(suitecut-context-worker-network-test context/context_worker_network_test.cc)
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-context-worker-network-test)
  target_compile_options(suitecut-context-worker-network-test PRIVATE -UNDEBUG -fexceptions)
  target_include_directories(suitecut-context-worker-network-test SYSTEM PRIVATE "${CEF_ROOT}")
  target_link_libraries(suitecut-context-worker-network-test PRIVATE libcef_dll_wrapper ${CEF_STANDARD_LIBS})
  target_compile_definitions(suitecut-context-worker-network-test PRIVATE
    SUITECUT_TEST_CEF_LIBRARY="${CEF_ROOT}/Release/Chromium Embedded Framework.framework/Chromium Embedded Framework")
  add_test(NAME native-context-worker-network COMMAND suitecut-context-worker-network-test)
  add_executable(suitecut-artifact-document-control-test artifacts/artifact_document_control_test.cc)
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-artifact-document-control-test)
  target_compile_options(suitecut-artifact-document-control-test PRIVATE -UNDEBUG -fexceptions)
  target_include_directories(suitecut-artifact-document-control-test SYSTEM PRIVATE "${CEF_ROOT}")
  target_link_libraries(suitecut-artifact-document-control-test PRIVATE libcef_dll_wrapper ${CEF_STANDARD_LIBS})
  target_compile_definitions(suitecut-artifact-document-control-test PRIVATE
    SUITECUT_TEST_CEF_LIBRARY="${CEF_ROOT}/Release/Chromium Embedded Framework.framework/Chromium Embedded Framework")
  add_test(NAME native-artifact-documents COMMAND suitecut-artifact-document-control-test)
endif()

add_executable(suitecut-stream-prestart-test media/stream_prestart_test.cc media/stream_pipeline.cc media/media_pipeline.cc)
target_compile_features(suitecut-stream-prestart-test PRIVATE cxx_std_20)
target_compile_options(suitecut-stream-prestart-test PRIVATE -Wall -Wextra -Werror -UNDEBUG -fexceptions)
target_link_libraries(suitecut-stream-prestart-test PRIVATE Threads::Threads yuv)
if(APPLE)
  target_link_libraries(suitecut-stream-prestart-test PRIVATE suitecut-mac-capture suitecut-media-activity)
endif()
add_test(NAME native-stream-prestart COMMAND suitecut-stream-prestart-test)

if(UNIX AND NOT APPLE)
  add_executable(suitecut-streaming-controls-test media/streaming_controls_test.cc media/streaming_controls.cc media/stream_pipeline.cc media/media_pipeline.cc)
  target_compile_features(suitecut-streaming-controls-test PRIVATE cxx_std_20)
  target_compile_options(suitecut-streaming-controls-test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
  target_link_libraries(suitecut-streaming-controls-test PRIVATE Threads::Threads yuv)
  add_executable(suitecut-stream-pipeline-test media/stream_pipeline_test.cc media/stream_pipeline.cc media/media_pipeline.cc)
  target_compile_features(suitecut-stream-pipeline-test PRIVATE cxx_std_20)
  target_compile_options(suitecut-stream-pipeline-test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
  target_link_libraries(suitecut-stream-pipeline-test PRIVATE Threads::Threads yuv)
  add_executable(suitecut-stream-reconnect-test media/stream_reconnect_test.cc media/streaming_controls.cc media/stream_pipeline.cc media/media_pipeline.cc)
  target_compile_features(suitecut-stream-reconnect-test PRIVATE cxx_std_20)
  target_compile_options(suitecut-stream-reconnect-test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
  target_link_libraries(suitecut-stream-reconnect-test PRIVATE Threads::Threads yuv)
  foreach(stream_timing IN ITEMS timing timing-boundaries)
    string(REPLACE "-" "_" stream_timing_source "${stream_timing}")
    add_executable(suitecut-stream-${stream_timing}-test media/stream_${stream_timing_source}_test.cc media/stream_pipeline.cc media/media_pipeline.cc)
    target_compile_features(suitecut-stream-${stream_timing}-test PRIVATE cxx_std_20)
    target_compile_options(suitecut-stream-${stream_timing}-test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
    target_link_libraries(suitecut-stream-${stream_timing}-test PRIVATE Threads::Threads yuv)
  endforeach()
  find_program(SUITECUT_TEST_FFMPEG ffmpeg)
  if(SUITECUT_TEST_FFMPEG)
    add_test(NAME native-media-pipeline COMMAND suitecut-media-pipeline-test "${SUITECUT_TEST_FFMPEG}" "${CMAKE_BINARY_DIR}/media-pipeline-proof")
    add_test(NAME native-recording-controls COMMAND suitecut-recording-controls-test "${SUITECUT_TEST_FFMPEG}" "${CMAKE_BINARY_DIR}/recording-controls-proof")
    add_test(NAME native-recording-automatic-fast-close COMMAND suitecut-recording-controls-test "${SUITECUT_TEST_FFMPEG}" "${CMAKE_BINARY_DIR}/recording-automatic-fast-close-proof" automatic-fast-close)
    set_tests_properties(native-recording-automatic-fast-close PROPERTIES TIMEOUT 120)
    add_test(NAME native-streaming-controls COMMAND suitecut-streaming-controls-test "${SUITECUT_TEST_FFMPEG}" "${CMAKE_BINARY_DIR}/streaming-controls-proof")
    add_test(NAME native-stream-reconnect COMMAND suitecut-stream-reconnect-test "${SUITECUT_TEST_FFMPEG}" "${CMAKE_BINARY_DIR}/stream-reconnect-proof")
    add_test(NAME native-stream-pipeline COMMAND suitecut-stream-pipeline-test "${SUITECUT_TEST_FFMPEG}" "${CMAKE_BINARY_DIR}/stream-pipeline-proof")
    add_test(NAME native-stream-timing COMMAND suitecut-stream-timing-test "${SUITECUT_TEST_FFMPEG}" "${CMAKE_BINARY_DIR}/stream-timing-proof")
    add_test(NAME native-stream-timing-boundaries COMMAND suitecut-stream-timing-boundaries-test "${SUITECUT_TEST_FFMPEG}" "${CMAKE_BINARY_DIR}/stream-timing-boundaries-proof")
    set_tests_properties(native-media-pipeline native-recording-controls native-stream-pipeline native-streaming-controls native-stream-reconnect
      native-stream-timing native-stream-timing-boundaries PROPERTIES TIMEOUT 120)
    # Real-time media checks: CI skips the local-only label (docs/ci.md).
    set_property(TEST native-media-pipeline native-recording-controls native-recording-automatic-fast-close
      native-stream-pipeline native-streaming-controls native-stream-reconnect
      native-stream-timing native-stream-timing-boundaries APPEND PROPERTY LABELS local-only)
  endif()
endif()

# The ZIP writer HAR archives use.
suitecut_check(trace-archive CXX20 ASSERTS SOURCES trace/trace_archive_test.cc trace/trace_archive.cc)

# Background file jobs must retire physically after the last CEF page closes.
suitecut_check(trace-background CXX20 ASSERTS EXCEPTIONS SOURCES trace/trace_background_test.cc LIBS Threads::Threads)
suitecut_check(worker-budget CXX20 ASSERTS EXCEPTIONS STRICT SOURCES work/worker_budget_test.cc LIBS Threads::Threads)
if(OS_LINUX)
  # Defines pthread_create in the executable, so a std::thread really fails to start.
  suitecut_check(trace-background-start-failure CXX20 ASSERTS EXCEPTIONS STRICT SOURCES trace/trace_background_start_failure_test.cc LIBS Threads::Threads ${CMAKE_DL_LIBS})
endif()

# Profile-scoped cookies preserve actual Chromium partition metadata.
suitecut_check(cookie-controls CEF ASSERTS SOURCES http/cookie_controls_test.cc http/cookie_controls.cc)

# Native context geolocation retains dispatched ownership through actual acknowledgments.
suitecut_check(context-geolocation CXX20 ASSERTS STRICT SOURCES context/context_geolocation_test.cc)

# The macOS geolocation fallback activates only for a granted, emulated position under system denial.
suitecut_check(context-geolocation-fallback CXX20 ASSERTS STRICT SOURCES context/context_geolocation_fallback_test.cc context/context_geolocation_fallback.cc)
find_program(SUITECUT_TEST_NODE node)
if(SUITECUT_TEST_NODE)
  add_test(NAME native-context-geolocation-fallback-script
    COMMAND "${SUITECUT_TEST_NODE}" "${CMAKE_CURRENT_SOURCE_DIR}/context/context_geolocation_fallback_script_test.mjs"
            "${CMAKE_CURRENT_SOURCE_DIR}/context/context_geolocation_fallback.cc")
endif()

# Distinct native WebDriver key grammar; ordinary type/press stay independent.
suitecut_check(send-keys-sequence CXX20 ASSERTS STRICT SOURCES input/send_keys_sequence_test.cc)

# Registered native permission settings and alias union retain deny/grant policy.
add_executable(suitecut-context-permissions-test context/context_permissions_test.cc)
target_compile_features(suitecut-context-permissions-test PRIVATE cxx_std_20)
target_include_directories(suitecut-context-permissions-test SYSTEM PRIVATE "${CEF_ROOT}")
target_compile_options(suitecut-context-permissions-test PRIVATE -UNDEBUG -Wall -Wextra -Werror)
add_test(NAME native-context-permissions COMMAND suitecut-context-permissions-test)

# Scope admission is atomic and fails closed before native document navigation.
suitecut_check(context-permission-scopes CXX20 ASSERTS STRICT SOURCES context/context_permission_scopes_test.cc)

# Shared actual-session Debugger leases, raw ownership and retained pause fences.
target_sources(suitecut-browser PRIVATE debugger/debugger_domains.cc)
suitecut_check(debugger-domains CEF CXX20 ASSERTS SOURCES debugger/debugger_domains_test.cc debugger/debugger_domains.cc LIBS OpenSSL::Crypto)

# Exercise the actual Source sender include with controlled protocol receipts.
suitecut_check(debugger-source-glue CEF CXX20 ASSERTS SOURCES debugger/debugger_source_glue_test.cc debugger/debugger_domains.cc LIBS OpenSSL::Crypto)


# PNG dimensions and pixel arithmetic do not require a live CEF runtime.
suitecut_check(screenshot-pixels CXX20 ASSERTS EXCEPTIONS SOURCES artifacts/screenshot_pixels_test.cc artifacts/screenshot_pixels.cc)
if(OS_LINUX)
  # CefImage release requires actual initialized browser/UI infrastructure.
  # The probe preserves the normal renderer/GPU sandbox and validates real
  # background decode/encode retirement plus two native OnPaint opportunities.
  add_executable(suitecut-screenshot-comparison-test app/screenshot_browser_probe.cc artifacts/screenshot_compare_control_test.cc artifacts/screenshot_compare.cc artifacts/screenshot_artifact_files.cc artifacts/screenshot_inputs.cc artifacts/screenshot_png_codec.cc artifacts/screenshot_pixels.cc)
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-screenshot-comparison-test)
  target_compile_features(suitecut-screenshot-comparison-test PRIVATE cxx_std_20)
  target_compile_options(suitecut-screenshot-comparison-test PRIVATE -UNDEBUG -fexceptions)
  target_include_directories(suitecut-screenshot-comparison-test SYSTEM PRIVATE "${CEF_ROOT}")
  target_link_libraries(suitecut-screenshot-comparison-test libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS} Threads::Threads)
  set_target_properties(suitecut-screenshot-comparison-test PROPERTIES BUILD_RPATH "$ORIGIN")
  add_dependencies(suitecut-screenshot-comparison-test suitecut-browser)
  add_test(NAME native-screenshot-comparison COMMAND suitecut-screenshot-comparison-test)
  set_tests_properties(native-screenshot-comparison PROPERTIES TIMEOUT 20)
endif()

# Node display captions use genuine Inspector metadata and no live browser.
suitecut_check(dom-handle-preview CXX20 ASSERTS SOURCES dom/dom_handle_preview_test.cc)

# Screenshot baseline admission and actual filesystem receipt ownership.
add_executable(suitecut-screenshot-input-test artifacts/screenshot_inputs.cc artifacts/screenshot_inputs_test.cc)
target_compile_features(suitecut-screenshot-input-test PRIVATE cxx_std_20)
target_compile_options(suitecut-screenshot-input-test PRIVATE -UNDEBUG -fexceptions)
target_link_libraries(suitecut-screenshot-input-test Threads::Threads)
add_test(NAME native-screenshot-input COMMAND suitecut-screenshot-input-test)
if(OS_LINUX)
  add_executable(suitecut-screenshot-input-syscall-test artifacts/screenshot_inputs.cc artifacts/screenshot_inputs_syscall_test.cc)
  target_compile_features(suitecut-screenshot-input-syscall-test PRIVATE cxx_std_20)
  target_compile_options(suitecut-screenshot-input-syscall-test PRIVATE -UNDEBUG -fexceptions)
  target_link_libraries(suitecut-screenshot-input-syscall-test Threads::Threads)
  target_link_options(suitecut-screenshot-input-syscall-test PRIVATE "LINKER:--wrap=read" "LINKER:--wrap=close")
  add_test(NAME native-screenshot-input-syscall COMMAND suitecut-screenshot-input-syscall-test)
  set_tests_properties(native-screenshot-input-syscall PROPERTIES TIMEOUT 10)
endif()

suitecut_check(visibility-snapshot-controls CXX20 ASSERTS STRICT SOURCES dom/visibility_snapshot_controls_test.cc)

# Purpose-bound screenshot/PDF configuration admissions retain actual receipts.
add_executable(suitecut-artifact-config-input-test artifacts/screenshot_inputs.cc artifacts/artifact_config_inputs_test.cc)
target_compile_features(suitecut-artifact-config-input-test PRIVATE cxx_std_20)
target_compile_options(suitecut-artifact-config-input-test PRIVATE -Wall -Wextra -Werror -UNDEBUG -fexceptions)
target_link_libraries(suitecut-artifact-config-input-test Threads::Threads)
add_test(NAME native-artifact-config-input COMMAND suitecut-artifact-config-input-test)
suitecut_check(artifact-config-receipts CXX20 ASSERTS STRICT SOURCES artifacts/artifact_config_receipts_test.cc)

# Genuine snapshot-reference metadata and retained Source-wrapper ownership.
suitecut_check(snapshot-reference-controls CXX20 ASSERTS STRICT SOURCES snapshots/snapshot_reference_controls_test.cc)
suitecut_check(stable-reference CXX20 ASSERTS STRICT SOURCES snapshots/stable_reference_test.cc)
suitecut_check(snapshot-reference-batch CXX20 ASSERTS STRICT SOURCES snapshots/snapshot_reference_batch_test.cc)
foreach(reference_test dispatch metadata projection plan)
  set(reference_target suitecut-snapshot-reference-${reference_test}-test)
  add_executable(${reference_target} snapshots/snapshot_reference_${reference_test}_test.cc)
  SET_EXECUTABLE_TARGET_PROPERTIES(${reference_target})
  target_compile_features(${reference_target} PRIVATE cxx_std_20)
  target_compile_options(${reference_target} PRIVATE -UNDEBUG -fexceptions)
  target_include_directories(${reference_target} SYSTEM PRIVATE "${CEF_ROOT}")
  target_link_libraries(${reference_target} libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS})
  set_target_properties(${reference_target} PROPERTIES BUILD_RPATH "$ORIGIN")
  add_test(NAME native-snapshot-reference-${reference_test} COMMAND ${reference_target})
endforeach()


# Actual frame-content homographies and the shared selected/fixed geometry path.
suitecut_check(element-bounds-geometry CXX20 ASSERTS STRICT SOURCES dom/element_bounds_geometry_test.cc)
suitecut_check(closed-shadow-roots CXX20 ASSERTS STRICT SOURCES dom/closed_shadow_roots_test.cc)
suitecut_check(element-bounds-controller CEF CXX20 ASSERTS SOURCES dom/element_bounds_controller_test.cc)

# Actual selected-node adoption, native predicate polling and retained receipts.
suitecut_check(locator-predicate CEF CXX20 ASSERTS SOURCES locators/locator_predicate_test.cc)

# Native structured semantic capture and original publication ownership.
suitecut_check(aria-json CEF CXX20 ASSERTS SOURCES dom/aria_json_test.cc)

# Genuine backend-frame identity and atomic reference forest coordination.
suitecut_check(snapshot-reference-frames CEF CXX20 ASSERTS EXCEPTIONS STRICT SOURCES snapshots/snapshot_reference_frames_test.cc)

add_executable(suitecut-selector-wait-source-test locators/selector_wait_source_test.cc)
SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-selector-wait-source-test)
target_compile_features(suitecut-selector-wait-source-test PRIVATE cxx_std_20)
target_compile_options(suitecut-selector-wait-source-test PRIVATE -UNDEBUG)
add_dependencies(suitecut-selector-wait-source-test libcef_dll_wrapper)
target_link_libraries(suitecut-selector-wait-source-test libcef_lib libcef_dll_wrapper ${CEF_STANDARD_LIBS})
set_target_properties(suitecut-selector-wait-source-test PROPERTIES BUILD_RPATH "${CEF_BINARY_DIR}")
add_test(NAME native-selector-wait-source COMMAND suitecut-selector-wait-source-test)


suitecut_check(expectation-deadline CXX20 ASSERTS STRICT SOURCES artifacts/expectation_deadline_test.cc)

suitecut_check(assertion-deadline-controls CXX20 ASSERTS STRICT SOURCES artifacts/assertion_deadline_controls_test.cc)
add_executable(suitecut-assertion-deadline-source-test artifacts/assertion_deadline_source_test.cc)
SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-assertion-deadline-source-test)
target_compile_features(suitecut-assertion-deadline-source-test PRIVATE cxx_std_20)
target_compile_options(suitecut-assertion-deadline-source-test PRIVATE -UNDEBUG -fexceptions -Wall -Wextra -Werror)
target_include_directories(suitecut-assertion-deadline-source-test SYSTEM PRIVATE "${CEF_ROOT}")
target_link_libraries(suitecut-assertion-deadline-source-test PRIVATE libcef_lib libcef_dll_wrapper)
add_test(NAME native-assertion-deadline-source COMMAND suitecut-assertion-deadline-source-test)

foreach(unroute_check har_work_receipts context_unroute_waits context_unroute_all har_work_producers network_context_unroute)
  string(REPLACE "_" "-" unroute_name "${unroute_check}")
  suitecut_engine_source(unroute_file ${unroute_check}_test.cc)
  add_executable(suitecut-${unroute_name}-test ${unroute_file})
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-${unroute_name}-test)
  target_compile_features(suitecut-${unroute_name}-test PRIVATE cxx_std_20)
  target_compile_options(suitecut-${unroute_name}-test PRIVATE -UNDEBUG -fexceptions -Wall -Wextra -Werror)
  target_include_directories(suitecut-${unroute_name}-test SYSTEM PRIVATE "${CEF_ROOT}")
  target_link_libraries(suitecut-${unroute_name}-test PRIVATE libcef_lib libcef_dll_wrapper)
  add_test(NAME native-${unroute_name} COMMAND suitecut-${unroute_name}-test)
endforeach()

# Requests of detached targets retire; a full response table evicts instead of failing.

# Completed creation really destroys watchdog captures before discharging work.
suitecut_check(creation-watchdog CXX20 ASSERTS EXCEPTIONS STRICT SOURCES work/creation_watchdog_test.cc)
set_tests_properties(native-creation-watchdog PROPERTIES TIMEOUT 30)

# Assertion-only retained renderer/restore/view ownership. These controls use the
# same includes as Source; activation is supplied by the complete adapter.
foreach(screenshot_check retirement sender controller cleanup capture)
  add_executable(suitecut-screenshot-assertion-${screenshot_check}-test artifacts/screenshot_assertion_${screenshot_check}_test.cc)
  SET_EXECUTABLE_TARGET_PROPERTIES(suitecut-screenshot-assertion-${screenshot_check}-test)
  target_compile_features(suitecut-screenshot-assertion-${screenshot_check}-test PRIVATE cxx_std_20)
  target_compile_options(suitecut-screenshot-assertion-${screenshot_check}-test PRIVATE -UNDEBUG -fexceptions -Wall -Wextra -Werror)
  target_include_directories(suitecut-screenshot-assertion-${screenshot_check}-test SYSTEM PRIVATE "${CEF_ROOT}")
  target_link_libraries(suitecut-screenshot-assertion-${screenshot_check}-test PRIVATE libcef_lib libcef_dll_wrapper)
  add_test(NAME native-screenshot-assertion-${screenshot_check} COMMAND suitecut-screenshot-assertion-${screenshot_check}-test)
endforeach()
# Holds fsync open through the GNU linker's --wrap, which Apple's linker lacks.
if(OS_LINUX)
  add_executable(suitecut-screenshot-artifact-files-test artifacts/screenshot_artifact_files_test.cc artifacts/screenshot_artifact_files.cc)
  target_compile_features(suitecut-screenshot-artifact-files-test PRIVATE cxx_std_20)
  target_compile_options(suitecut-screenshot-artifact-files-test PRIVATE -UNDEBUG -fexceptions -Wall -Wextra -Werror)
  target_link_libraries(suitecut-screenshot-artifact-files-test PRIVATE Threads::Threads)
  target_link_options(suitecut-screenshot-artifact-files-test PRIVATE -Wl,--wrap=fsync)
  add_test(NAME native-screenshot-artifact-files COMMAND suitecut-screenshot-artifact-files-test)
endif()

# Actual page-target activation ACK; no synthetic window/focus observation.
include(cmake/page_activation.cmake)
suitecut_check(targeted-keyboard CEF CXX20 ASSERTS EXCEPTIONS STRICT SOURCES input/targeted_keyboard_test.cc)

suitecut_check(idle-controls CXX20 ASSERTS STRICT SOURCES lifecycle/idle_controls_test.cc)

# Keep ordinary SDK/engine builds focused on the browser. Existing component
# controls remain available by explicit target or as an opt-in default build.
# CEF's SET_*_TARGET_PROPERTIES macros add the SDK as an ordinary include, so
# checks built with -Wextra -Werror would fail on the SDK's own headers. Mark
# it as a system include on every target here, including ones added later.
get_property(suitecut_all_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(suitecut_target IN LISTS suitecut_all_targets)
  get_target_property(suitecut_target_type ${suitecut_target} TYPE)
  if(NOT suitecut_target_type STREQUAL "INTERFACE_LIBRARY" AND NOT suitecut_target_type STREQUAL "UTILITY")
    target_include_directories(${suitecut_target} SYSTEM PRIVATE "${CEF_ROOT}")
  endif()
endforeach()
option(SUITECUT_BUILD_BROWSER_CHECKS "Include native browser checks in the default build" OFF)
if(NOT SUITECUT_BUILD_BROWSER_CHECKS)
  get_property(suitecut_browser_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
  foreach(suitecut_browser_target IN LISTS suitecut_browser_targets)
    if(suitecut_browser_target MATCHES "-test$")
      set_target_properties(${suitecut_browser_target} PROPERTIES EXCLUDE_FROM_ALL TRUE)
    endif()
  endforeach()
endif()

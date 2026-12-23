cmake_minimum_required(VERSION 3.20)
# macOS 14 is the oldest release the session service and the embed kit support.
set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0" CACHE STRING "Minimum macOS version")
project(SuiteCutClient VERSION 0.1.2 LANGUAGES C CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
set(suitecut_standalone OFF)
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
  set(suitecut_standalone ON)
  include(CTest)
endif()
set(suitecut_tests_default OFF)
if(suitecut_standalone)
  set(suitecut_tests_default ${BUILD_TESTING})
endif()
option(SUITECUT_CLIENT_BUILD_TESTS "Build SDK unit and integration executables" ${suitecut_tests_default})
option(SUITECUT_CLIENT_BUILD_EXAMPLES "Build SDK command-line examples" ${suitecut_standalone})
option(SUITECUT_CLIENT_SANITIZERS "Enable address and undefined behavior checks" OFF)
set(suitecut_session_default OFF)
if(suitecut_standalone AND NOT WIN32)
  set(suitecut_session_default ON)
endif()
option(SUITECUT_CLIENT_BUILD_SESSION "Build the suitecut-session service" ${suitecut_session_default})
if(SUITECUT_CLIENT_BUILD_SESSION AND WIN32)
  message(FATAL_ERROR "suitecut-session is not ported to Windows yet")
endif()

# Compiled-in source paths name files from the repository, never the build
# machine's folders.
get_filename_component(suitecut_repository "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
add_compile_options("-ffile-prefix-map=${suitecut_repository}/=")

find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(ZLIB REQUIRED)
include(cmake/Modules.cmake)
add_subdirectory(src)

# Object modules enforce private include boundaries and compile once. Keep one
# archive/dylib and the existing C ABI instead of introducing inter-library ABI
# and static archive ordering requirements for existing SDK consumers.
add_library(suitecut_client)
add_library(SuiteCut::Client ALIAS suitecut_client)
foreach(module IN LISTS suitecut_client_modules)
  target_sources(suitecut_client PRIVATE $<TARGET_OBJECTS:${module}>)
endforeach()
set_target_properties(suitecut_client PROPERTIES
  EXPORT_NAME Client VERSION ${PROJECT_VERSION}
  SOVERSION ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR})
target_compile_features(suitecut_client PUBLIC cxx_std_20)
target_include_directories(suitecut_client PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(suitecut_client PRIVATE Threads::Threads OpenSSL::SSL OpenSSL::Crypto ZLIB::ZLIB)
if(APPLE)
  # embed.h's frame receiver and runtime signature check.
  target_link_libraries(suitecut_client PRIVATE "-framework CoreFoundation" "-framework IOSurface" "-framework Security" bsm)
endif()
if(WIN32)
  target_link_libraries(suitecut_client PRIVATE ws2_32)
  if(BUILD_SHARED_LIBS)
    target_compile_definitions(suitecut_sdk_c_api PRIVATE SUITECUT_CLIENT_SHARED SUITECUT_CLIENT_BUILD)
    target_compile_definitions(suitecut_client INTERFACE SUITECUT_CLIENT_SHARED)
  endif()
endif()
if(SUITECUT_CLIENT_SANITIZERS)
  target_compile_options(suitecut_client INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(suitecut_client PUBLIC -fsanitize=address,undefined)
endif()

if(SUITECUT_CLIENT_BUILD_SESSION OR SUITECUT_CLIENT_BUILD_EXAMPLES)
  add_subdirectory(session)
endif()
if(SUITECUT_CLIENT_BUILD_EXAMPLES)
  add_subdirectory(examples)
endif()
if(SUITECUT_CLIENT_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
include(cmake/Install.cmake)

// SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <string>
#include <system_error>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace suitecut::control {
// The directory this executable runs from. A full runtime keeps FFmpeg and
// ffprobe beside its executables; the control and session programs and the
// recorder look for them there.
inline std::filesystem::path executable_directory(const char* argument) {
  std::error_code error;
#ifdef __linux__
  const auto executable = std::filesystem::canonical("/proc/self/exe", error);
  if (!error) return executable.parent_path();
#elif defined(__APPLE__)
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string path(size, '\0');
  if (_NSGetExecutablePath(path.data(), &size) == 0) {
    const auto executable = std::filesystem::canonical(path.c_str(), error);
    if (!error) return executable.parent_path();
  }
#endif
  const auto executable = std::filesystem::canonical(argument, error);
  return error ? std::filesystem::path{} : executable.parent_path();
}
// The bundled copy of a media tool when the runtime has one, else nothing.
inline std::string bundled_tool(const std::filesystem::path& bin, const char* name) {
  std::error_code error;
  const auto bundled = bin / name;
  return !bin.empty() && std::filesystem::is_regular_file(bundled, error) ? bundled.string()
                                                                          : std::string{};
}
}  // namespace suitecut::control

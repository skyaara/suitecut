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
  // The directory of a file that exists, else nothing.
  const auto directory = [](const std::filesystem::path& file) {
    std::error_code error;
    const auto resolved = std::filesystem::canonical(file, error);
    return error ? std::filesystem::path{} : resolved.parent_path();
  };
#ifdef __linux__
  if (const auto found = directory("/proc/self/exe"); !found.empty()) return found;
#elif defined(__APPLE__)
  uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  std::string path(size, '\0');
  if (_NSGetExecutablePath(path.data(), &size) == 0)
    if (const auto found = directory(path.c_str()); !found.empty()) return found;
#endif
  return directory(argument);
}
// The bundled copy of a media tool when the runtime has one, else nothing.
inline std::string bundled_tool(const std::filesystem::path& bin, const char* name) {
  std::error_code error;
  const auto bundled = bin / name;
  return !bin.empty() && std::filesystem::is_regular_file(bundled, error) ? bundled.string()
                                                                          : std::string{};
}
}  // namespace suitecut::control

// SPDX-License-Identifier: MIT
// An agent's files root: see FilesRoot in agent.hpp.
#include "suitecut/agent.hpp"

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <functional>
#include <set>
#include <string_view>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace suitecut {
namespace {
namespace fs = std::filesystem;
[[noreturn]] void refuse(const std::string& why) { throw PathRefused(why); }
// Whether |path| is |root| or inside it; both are resolved.
bool under(const fs::path& path, const fs::path& root) {
  auto p = path.begin();
  for (auto r = root.begin(); r != root.end(); ++r, ++p)
    if (p == path.end() || *p != *r) return false;
  return true;
}
// Field names that name a file the engine reads or writes, which the family
// rules below do not place: refused when an agent sends them.
bool names_file(std::string_view key) {
  if (key == "framePath") return false;  // selectors, not a file
  return key == "path" || key == "file" || key == "directory" ||
         (key.size() > 4 && key.ends_with("Path")) || key.ends_with("Directory");
}
}  // namespace

FilesRoot::FilesRoot(const std::string& directory) {
#ifdef _WIN32
  (void)directory;
  throw std::runtime_error("An agent files root currently requires POSIX");
#else
  if (directory.empty() || directory.find('\0') != std::string::npos ||
      !fs::path(directory).is_absolute())
    throw std::invalid_argument("The files root is an absolute directory");
  if (::mkdir(directory.c_str(), 0700) != 0 && errno != EEXIST)
    throw std::runtime_error("Cannot make the files root " + directory + ": " +
                             std::strerror(errno));
  struct stat status{};
  if (::stat(directory.c_str(), &status) != 0 || !S_ISDIR(status.st_mode))
    throw std::invalid_argument("The files root is not a directory: " + directory);
  root_ = fs::canonical(directory).string();
#endif
}

std::string FilesRoot::check(const std::string& supplied, FileUse use) const {
#ifdef _WIN32
  (void)supplied;
  (void)use;
  refuse("An agent files root currently requires POSIX");
#else
  if (supplied.empty() || supplied.find('\0') != std::string::npos)
    refuse("A file path is a nonempty string without NUL");
  const fs::path given(supplied), root(root_);
  for (const auto& part : given)
    if (part == "..") refuse("A path may not use ..: " + supplied);
  auto full = (given.is_absolute() ? given : root / given).lexically_normal();
  if (!full.has_filename()) full = full.parent_path();  // a trailing slash
  std::error_code error;
  // The root itself, by any of its spellings, as a directory.
  if (use == FileUse::directory) {
    const auto itself = fs::canonical(full, error);
    if (!error && itself == root) return root_;
  }
  const auto parent = fs::canonical(full.parent_path(), error);
  if (error || !under(parent, root))
    refuse("Not in this session's files root (" + root_ + "): " + supplied);
  const auto target = (parent / full.filename()).string();
  if (use == FileUse::read) {
    const int fd = ::open(target.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
      if (errno == ELOOP) refuse("A symbolic link, which an agent may not name: " + supplied);
      if (errno == ENOENT) refuse("No such file in the files root: " + supplied);
      refuse("Cannot open " + supplied + ": " + std::strerror(errno));
    }
    struct stat status{};
    const bool regular = ::fstat(fd, &status) == 0 && S_ISREG(status.st_mode);
    ::close(fd);
    if (!regular) refuse("Not a regular file: " + supplied);
    return target;
  }
  struct stat status{};
  if (::lstat(target.c_str(), &status) == 0) {
    if (S_ISLNK(status.st_mode))
      refuse("A symbolic link, which an agent may not name: " + supplied);
    if (use == FileUse::create)
      refuse("Already exists; an agent's new file never replaces one: " + supplied);
    if (!S_ISDIR(status.st_mode)) refuse("Not a directory: " + supplied);
    return target;
  }
  if (errno != ENOENT) refuse("Cannot check " + supplied + ": " + std::strerror(errno));
  if (use == FileUse::directory && ::mkdir(target.c_str(), 0700) != 0 && errno != EEXIST)
    refuse("Cannot make the directory " + supplied + ": " + std::strerror(errno));
  return target;
#endif
}

Json FilesRoot::check_command(const std::string& family, const Json& fields) const {
  if (!fields.is_object()) return fields;
  Json out = fields;
  const auto action = fields.contains("action") && fields.at("action").is_string()
                          ? fields.at("action").as_string()
                          : std::string();
  std::set<std::string> placed;
  const auto place = [&](const char* key, FileUse use) {
    if (!out.contains(key)) return;
    if (!out.at(key).is_string()) refuse(std::string(key) + " is a path string");
    out[key] = check(out.at(key).as_string(), use);
    placed.insert(key);
  };
  // What each family's own path field means.
  if (family == "download") {
    if (action == "setDirectory") place("path", FileUse::directory);
    if (action == "saveAs") place("path", FileUse::create);
  } else if (family == "recording" || family == "streaming") {
    place("path", FileUse::create);
    place("outputPath", FileUse::create);
  } else if (family == "tracing" || family == "profiler") {
    place("path", FileUse::create);
  } else if (family == "network") {
    // harStart and exportHar write a HAR; a route replays one.
    place("path", action == "harStart" || action == "exportHar" ? FileUse::create : FileUse::read);
  }
  // Then every field, at any depth: uploads and DevTools' download directory
  // are checked; programs and any other file are refused.
  const std::function<void(Json&, bool)> walk = [&](Json& value, bool top) {
    if (value.is_array()) {
      for (auto& item : value.as_array()) walk(item, false);
      return;
    }
    if (!value.is_object()) return;
    for (auto& [key, item] : value.as_object()) {
      if (top && placed.contains(key)) continue;
      // Cookie and origin-private-file-system paths are names inside the
      // browser, not files on this machine.
      if (key == "cookies" || key == "opfs") continue;
      if (key == "ffmpegPath" || key == "ffprobePath")
        refuse(key + " names a program to run; only the host sets it");
      if (key == "files" && item.is_array()) {
        for (auto& file : item.as_array()) {
          if (file.is_string())
            file = check(file.as_string(), FileUse::read);
          else if (file.is_object() && file.contains("path") && file.at("path").is_string()) {
            const bool folder = file.contains("directory") && file.at("directory") == Json(true);
            file["path"] =
                check(file.at("path").as_string(), folder ? FileUse::directory : FileUse::read);
          } else
            refuse("Each file is a path string or {path}");
        }
        continue;
      }
      if (key == "downloadPath" && item.is_string()) {
        item = check(item.as_string(), FileUse::directory);
        continue;
      }
      if (names_file(key) && (item.is_string() || item.is_array()))
        refuse(key + " names a file this command does not take from an agent; use its own tool");
      walk(item, false);
    }
  };
  walk(out, true);
  return out;
}
}  // namespace suitecut

// SPDX-License-Identifier: MIT
#pragma once
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
#endif

namespace suitecut {
class DownloadDescriptor {
 public:
  explicit DownloadDescriptor(int fd = -1) : fd_(fd) {}
  ~DownloadDescriptor() {
    if (fd_ >= 0) close(fd_);
  }
  DownloadDescriptor(const DownloadDescriptor&) = delete;
  DownloadDescriptor& operator=(const DownloadDescriptor&) = delete;
  int get() const { return fd_; }
  void Reset(int fd) {
    if (fd_ >= 0) close(fd_);
    fd_ = fd;
  }

 private:
  int fd_;
};

// Server filenames remain metadata; CEF only receives this private opaque path.
class DownloadFiles {
 public:
  explicit DownloadFiles(std::filesystem::path parent = std::filesystem::temp_directory_path()) {
    std::string pattern = (parent / "suitecut-download-XXXXXX").string();
    std::vector<char> name(pattern.begin(), pattern.end());
    name.push_back('\0');
    const auto root = mkdtemp(name.data());
    if (!root) throw std::runtime_error("Cannot create private native download directory");
    root_ = root;
    path_ = root_ + "/body.download";
  }
  ~DownloadFiles() { Remove(); }
  DownloadFiles(const DownloadFiles&) = delete;
  DownloadFiles& operator=(const DownloadFiles&) = delete;
  const std::string& path() const { return path_; }
  const std::string& directory() const { return root_; }
  std::uint64_t DiskBytes() const {
    std::uint64_t bytes = 0;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(root_, error)) {
      if (entry.is_regular_file(error) && !entry.is_symlink(error)) {
        const auto size = entry.file_size(error);
        if (!error) bytes += size;
      }
      error.clear();
    }
    return bytes;
  }
  bool HasOpenDescriptor() const {
#if defined(__linux__)
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd", error)) {
      const auto target = std::filesystem::read_symlink(entry.path(), error).string();
      if (!error && target.starts_with(root_ + "/")) return true;
      error.clear();
    }
#elif defined(__APPLE__)
    // macOS reports descriptor paths with symlinks resolved (/private/var/...).
    std::error_code error;
    const auto root = std::filesystem::weakly_canonical(root_, error).string() + "/";
    if (error) return false;
    const int listed = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, nullptr, 0);
    if (listed <= 0) return false;
    std::vector<proc_fdinfo> fds(static_cast<size_t>(listed) / sizeof(proc_fdinfo) + 16);
    const int bytes = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, fds.data(),
                                   static_cast<int>(fds.size() * sizeof(proc_fdinfo)));
    for (int index = 0; index < bytes / static_cast<int>(sizeof(proc_fdinfo)); ++index) {
      if (fds[index].proc_fdtype != PROX_FDTYPE_VNODE) continue;
      vnode_fdinfowithpath info{};
      if (proc_pidfdinfo(getpid(), fds[index].proc_fd, PROC_PIDFDVNODEPATHINFO, &info,
                         sizeof(info)) == sizeof(info) &&
          std::string(info.pvip.vip_path).starts_with(root))
        return true;
    }
#endif
    return false;
  }
  void Adopt(const std::string& actual) {
    if (actual.empty()) return;
    const auto path = std::filesystem::path(actual);
    if (!path.is_absolute() ||
        path.parent_path().lexically_normal() != std::filesystem::path(root_))
      throw std::runtime_error("CEF download path escaped its private native directory");
    path_ = path.string();
  }
  std::uint64_t Complete() {
    DownloadDescriptor file(open(path_.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    struct stat metadata{};
    if (file.get() < 0 || fstat(file.get(), &metadata) || !S_ISREG(metadata.st_mode) ||
        metadata.st_size < 0)
      throw std::runtime_error("Native download completed without a regular owned file");
    if (fchmod(file.get(), 0600))
      throw std::runtime_error("Cannot secure completed native download file");
    return static_cast<std::uint64_t>(metadata.st_size);
  }
  void Remove() noexcept {
    if (root_.empty()) return;
    std::error_code error;
    std::filesystem::remove_all(root_, error);
  }

 private:
  std::string root_, path_;
};

struct DownloadCopyResult {
  bool ok = false;
  std::string error;
  std::uint64_t bytes = 0;
};
// A files root confines where an agent's download may go: the host chose the
// root, so the root itself may be reached through a link, but nothing below it
// may be. Opens `directory`, which must be the root or under it, one component
// at a time with O_NOFOLLOW, and makes nothing. Returns -1 and sets `error`.
inline int OpenDirectoryInRoot(const std::string& root, const std::string& directory,
                               std::string& error) {
  namespace fs = std::filesystem;
  const auto refuse = [&](std::string why) {
    error = std::move(why);
    return -1;
  };
  if (root.empty() || root.find('\0') != std::string::npos || !fs::path(root).is_absolute() ||
      fs::path(root).lexically_normal() == fs::path("/"))
    return refuse("The files root must be an absolute directory other than /");
  if (directory.empty() || directory.find('\0') != std::string::npos ||
      !fs::path(directory).is_absolute())
    return refuse("Not in the files root (" + root + "): " + directory);
  for (const auto& part : fs::path(directory))
    if (part == "..") return refuse("A path may not use ..: " + directory);
  const auto base = fs::path(root).lexically_normal();
  auto inside = fs::path(directory).lexically_normal().lexically_relative(base);
  if (inside.empty() || (!inside.empty() && *inside.begin() == ".."))
    return refuse("Not in the files root (" + root + "): " + directory);
  int fd = open(base.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) return refuse("The files root is not a directory: " + root);
  for (const auto& part : inside) {
    if (part == "." || part.empty()) continue;
    const int next = openat(fd, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    const int reason = errno;
    close(fd);
    if (next < 0)
      return refuse(
          reason == ENOENT ? "No such directory in the files root (" + root + "): " + directory
          : reason == ELOOP || reason == ENOTDIR
              ? "A symbolic link or file, not a directory, in the files root: " + directory
              : "Cannot open a directory in the files root: " + directory);
    fd = next;
  }
  return fd;
}
// Saves a finished download to `destination`. With no root the host's path is
// taken as it is: missing directories are made and a file there is replaced.
// With a root (an agent's save) the destination must be in it, reached
// without a symbolic link, in a directory that exists, and must be new: the
// file is staged beside it and linked into place, which fails if a file appeared.
inline DownloadCopyResult CopyDownloadFile(const std::string& source,
                                           const std::string& destination,
                                           const std::atomic<bool>& canceled, double deadline,
                                           const std::function<double()>& now,
                                           const std::string& root = {}) {
  std::string temporary;
  DownloadDescriptor parent(-1);
  const auto cleanup = [&] {
    if (temporary.empty()) return;
    if (root.empty())
      unlink(temporary.c_str());
    else
      unlinkat(parent.get(), temporary.c_str(), 0);
  };
  const auto interrupted = [&]() -> std::string {
    if (canceled.load()) return "canceled";
    if (deadline && now() >= deadline)
      return "Timeout exceeded: native download saveAs exceeded its original action deadline";
    return "";
  };
  try {
    if (destination.empty() || destination.find('\0') != std::string::npos ||
        !std::filesystem::path(destination).is_absolute())
      throw std::invalid_argument("Native download saveAs requires an absolute destination path");
    if (const auto error = interrupted(); !error.empty()) return {false, error, 0};
    const auto target = std::filesystem::path(destination);
    const auto name = target.filename().string();
    DownloadDescriptor output(-1);
    if (root.empty()) {
      std::filesystem::create_directories(target.parent_path());
    } else {
      if (name.empty() || name == "." || name == "..")
        throw std::invalid_argument("Native download saveAs requires a file name: " + destination);
      std::string error;
      parent.Reset(OpenDirectoryInRoot(root, target.parent_path().string(), error));
      if (parent.get() < 0) throw std::invalid_argument(error);
      struct stat existing{};
      if (!fstatat(parent.get(), name.c_str(), &existing, AT_SYMLINK_NOFOLLOW))
        throw std::invalid_argument("Already exists; an agent's new file never replaces one: " +
                                    destination);
    }
    DownloadDescriptor input(open(source.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    struct stat metadata{};
    if (input.get() < 0 || fstat(input.get(), &metadata) || !S_ISREG(metadata.st_mode) ||
        metadata.st_size < 0)
      throw std::runtime_error("Native download source is unavailable");
    const auto expected = static_cast<std::uint64_t>(metadata.st_size);
    if (root.empty()) {
      std::string pattern = (target.parent_path() / ".suitecut-download-save-XXXXXX").string();
      std::vector<char> staged(pattern.begin(), pattern.end());
      staged.push_back('\0');
      output.Reset(mkstemp(staged.data()));
      if (output.get() >= 0) temporary = staged.data();
    } else {
      // mkstemp takes a path; in the opened directory the staging name is made here.
      std::random_device random;
      for (int attempt = 0; attempt < 16 && output.get() < 0; ++attempt) {
        const auto staged =
            ".suitecut-download-save-" + std::to_string(random()) + std::to_string(random());
        output.Reset(openat(parent.get(), staged.c_str(),
                            O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (output.get() >= 0)
          temporary = staged;
        else if (errno != EEXIST)
          break;
      }
    }
    if (output.get() < 0)
      throw std::runtime_error("Cannot create native download saveAs staging file");
    if (fchmod(output.get(), 0600) || fcntl(output.get(), F_SETFD, FD_CLOEXEC) < 0)
      throw std::runtime_error("Cannot secure native download saveAs staging file");
    std::vector<char> buffer(65536);
    std::uint64_t written = 0;
    while (true) {
      if (const auto error = interrupted(); !error.empty()) {
        cleanup();
        return {false, error, written};
      }
      ssize_t size = read(input.get(), buffer.data(), buffer.size());
      if (size < 0 && errno == EINTR) continue;
      if (size < 0) throw std::runtime_error("Cannot read native download source");
      if (!size) break;
      if (static_cast<std::uint64_t>(size) > expected - written)
        throw std::runtime_error("Native download source changed while copying");
      ssize_t offset = 0;
      while (offset < size) {
        if (const auto error = interrupted(); !error.empty()) {
          cleanup();
          return {false, error, written};
        }
        const auto count =
            write(output.get(), buffer.data() + offset, static_cast<size_t>(size - offset));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0)
          throw std::runtime_error("Cannot write native download saveAs staging file");
        offset += count;
        written += static_cast<std::uint64_t>(count);
      }
    }
    if (written != expected)
      throw std::runtime_error("Native download source changed while copying");
    if (fsync(output.get()))
      throw std::runtime_error("Cannot flush native download saveAs staging file");
    if (const auto error = interrupted(); !error.empty()) {
      cleanup();
      return {false, error, written};
    }
    if (root.empty()) {
      if (rename(temporary.c_str(), destination.c_str()))
        throw std::runtime_error("Cannot commit native download saveAs destination");
    } else {
      // A link fails when the name is taken, so a file that appeared since the
      // check above is never replaced.
      if (linkat(parent.get(), temporary.c_str(), parent.get(), name.c_str(), 0))
        throw std::runtime_error(
            errno == EEXIST
                ? "Already exists; an agent's new file never replaces one: " + destination
                : std::string("Cannot commit native download saveAs destination"));
      unlinkat(parent.get(), temporary.c_str(), 0);
    }
    temporary.clear();
    return {true, "", written};
  } catch (const std::exception& error) {
    cleanup();
    return {false, error.what(), 0};
  }
}
}  // namespace suitecut

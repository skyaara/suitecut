// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <fstream>
#include <limits>
#include <thread>
#include "artifacts/download_files.h"
#include "artifacts/download_budget.h"

int main() {
  using namespace suitecut;
  const auto root = std::filesystem::temp_directory_path();
  auto files = std::make_shared<DownloadFiles>();
  const auto directory = files->directory();
  struct stat info{};
  assert(!stat(directory.c_str(), &info));
  assert((info.st_mode & 0777) == 0700);
  const std::string bytes("\0\xff\x80\n", 4);
  {
    std::ofstream file(files->path(), std::ios::binary);
    file.write(bytes.data(), bytes.size());
  }
  assert(files->Complete() == 4);
  assert(files->DiskBytes() == 4);
  assert(!stat(files->path().c_str(), &info));
  assert((info.st_mode & 0777) == 0600);
  assert(!files->HasOpenDescriptor());
  {
    DownloadDescriptor fd(open(files->path().c_str(), O_RDONLY));
    assert(fd.get() >= 0);
    assert(files->HasOpenDescriptor());
  }
  assert(!files->HasOpenDescriptor());
  const auto destination = directory + "/nested-測試/é-copy.bin";
  std::atomic<bool> canceled{false};
  auto result = CopyDownloadFile(files->path(), destination, canceled, 0, [] { return 0.; });
  assert(result.ok && result.bytes == 4);
  {
    std::ifstream file(destination, std::ios::binary);
    const std::string actual((std::istreambuf_iterator<char>(file)), {});
    assert(actual == bytes);
  }
  canceled = true;
  result = CopyDownloadFile(files->path(), destination, canceled, 0, [] { return 0.; });
  assert(!result.ok && result.error.find("canceled") != std::string::npos);
  canceled = false;
  result = CopyDownloadFile(files->path(), destination, canceled, 10, [] { return 10.; });
  assert(!result.ok && result.error.find("Timeout") != std::string::npos);
  {
    std::ifstream file(destination, std::ios::binary);
    const std::string actual((std::istreambuf_iterator<char>(file)), {});
    assert(actual == bytes);
  }
  const auto symlink = directory + "/source-link";
  assert(!::symlink(files->path().c_str(), symlink.c_str()));
  assert(files->DiskBytes() == 4);
  assert(!CopyDownloadFile(symlink, destination, canceled, 0, [] { return 0.; }).ok);
  assert(!CopyDownloadFile(files->path(), "relative.bin", canceled, 0, [] { return 0.; }).ok);
  bool escaped = false;
  try {
    files->Adopt("/tmp/unowned-download");
  } catch (const std::runtime_error&) {
    escaped = true;
  }
  assert(escaped);
  for (const auto& entry :
       std::filesystem::directory_iterator(std::filesystem::path(destination).parent_path()))
    assert(!entry.path().filename().string().starts_with(".suitecut-download-save-"));
  {
    // An agent's save: kept to its files root, never through a link, never over a file.
    char made[] = "/tmp/suitecut-download-root-XXXXXX";
    assert(mkdtemp(made));
    const std::string files_root = std::filesystem::canonical(made).string();
    const auto save = [&](const std::string& to, const std::string& in) {
      return CopyDownloadFile(files->path(), to, canceled, 0, [] { return 0.; }, in);
    };
    const auto refused = [&](const std::string& to, const char* why) {
      const auto result = save(to, files_root);
      return !result.ok && result.error.find(why) != std::string::npos;
    };
    result = save(files_root + "/saved.bin", files_root);
    assert(result.ok && result.bytes == 4);
    {
      std::ifstream file(files_root + "/saved.bin", std::ios::binary);
      const std::string actual((std::istreambuf_iterator<char>(file)), {});
      assert(actual == bytes);
    }
    assert(refused(files_root + "/saved.bin", "Already exists"));
    assert(refused(files_root + "/missing/x.bin", "No such directory in the files root"));
    assert(!std::filesystem::exists(files_root + "/missing"));
    assert(refused(directory + "/outside.bin", "Not in the files root"));
    assert(refused(files_root + "/../outside.bin", "may not use .."));
    assert(!::symlink(directory.c_str(), (files_root + "/link").c_str()));
    assert(refused(files_root + "/link/through.bin", "symbolic link"));
    assert(!std::filesystem::exists(directory + "/through.bin"));
    assert(!::symlink((directory + "/target.bin").c_str(), (files_root + "/dangling").c_str()));
    assert(refused(files_root + "/dangling", "Already exists"));
    assert(!std::filesystem::exists(directory + "/target.bin"));
    assert(!save("/x.bin", "/").ok);
    std::filesystem::create_directory(files_root + "/sub");
    assert(save(files_root + "/sub/nested.bin", files_root).ok);
    std::string error;
    {
      DownloadDescriptor opened(OpenDirectoryInRoot(files_root, files_root, error));
      assert(opened.get() >= 0);
    }
    assert(OpenDirectoryInRoot(files_root, files_root + "/link", error) < 0);
    assert(OpenDirectoryInRoot(files_root, "/tmp", error) < 0);
    for (const auto& entry : std::filesystem::recursive_directory_iterator(
             files_root, std::filesystem::directory_options::none))
      assert(!entry.path().filename().string().starts_with(".suitecut-download-save-"));
    std::filesystem::remove_all(files_root);
  }
  // Accounting only: no per-file or total cap.
  auto quota = std::make_shared<DownloadQuota>();
  {
    auto lease = std::make_shared<DownloadQuotaLease>(quota);
    assert(lease->Add(64));
    assert(lease->Add(4ull << 30));
    assert(!lease->ReduceTo((4ull << 30) + 65));
    assert(quota->Used() == (4ull << 30) + 64);
    assert(lease->ReduceTo(4));
    assert(quota->Used() == 4);
    assert(!lease->Add(std::numeric_limits<std::uint64_t>::max()));
    assert(lease->Bytes() == 4 && quota->Used() == 4);
  }
  assert(quota->Used() == 0);
  std::vector<std::thread> workers;
  std::vector<std::shared_ptr<DownloadQuotaLease>> leases(32);
  for (size_t i = 0; i < leases.size(); ++i)
    workers.emplace_back([&, i] {
      auto lease = std::make_shared<DownloadQuotaLease>(quota);
      assert(lease->Add(512ull << 20));
      leases[i] = lease;
    });
  for (auto& worker : workers) {
    worker.join();
  }
  assert(quota->Used() == 32 * (512ull << 20));
  leases.clear();
  assert(quota->Used() == 0);
  files.reset();
  assert(!std::filesystem::exists(directory));
  for (int i = 0; i < 10000; ++i) {
    auto owner = std::make_shared<DownloadFiles>(root);
    const auto path = owner->directory();
    {
      std::ofstream output(owner->path(), std::ios::binary);
      output << "owned native file";
    }
    assert(owner->Complete() == 17);
    owner.reset();
    assert(!std::filesystem::exists(path));
  }
}

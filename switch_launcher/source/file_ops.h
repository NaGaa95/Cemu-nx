#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

// Folders and copies on the SD card, USB drives and SMB shares.

struct FolderEntry {
  std::string name;
  bool folder = false, file = false; // neither: a link
  uint64_t size = 0;
  int64_t modified = 0; // the SD card does not tell it
};

// Everything in a folder but "." and "..", in one pass: a stat() for each file costs five requests on the SD card, and on
// a USB drive it reads the folder again. False when the folder can't be read, or not to its end.
bool ListFolder(const std::string &path, std::vector<FolderEntry> &entries, const std::atomic_bool *cancel = nullptr);

// Deletes a file, a link, or a folder with everything in it. True when nothing is left.
bool RemoveTree(const std::string &path, const std::atomic_bool *cancel = nullptr);

// rename(), which does not replace a file on Horizon. The replaced one comes back when it fails.
bool RenameOver(const std::string &source, const std::string &destination);

// A copy of a file or a folder. Run() blocks; the rest is for the thread that shows its progress.
class FileCopy {
public:
  std::atomic<uint64_t> total{0}, done{0};
  std::atomic_bool cancelled{false};
  std::vector<std::string> only; // of a folder: just these entries, in lower case. Empty: all

  // A file at the destination is replaced once the copy is complete. A folder must not exist there yet.
  // What an unfinished copy has made is removed.
  bool Run(const std::string &source, const std::string &destination);
  std::string Item();
  // Why Run() failed, for the launcher's translations. Empty when it was cancelled.
  std::string Error() const { return cancelled ? "" : error_; }

private:
  struct Found {
    std::string path; // below the source
    bool folder;
    uint64_t size;
  };

  bool Measure(const std::string &source, const std::string &below);
  bool CopyFile(const std::string &source, const std::string &destination, uint64_t size);
  bool Fail(const char *error);

  std::vector<Found> found_;
  const char *error_ = "";
  std::mutex mutex_;
  std::string item_;
};

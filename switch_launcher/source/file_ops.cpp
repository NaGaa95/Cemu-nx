#include "file_ops.h"

#include <switch.h>
#ifndef __SWITCH2__
#include <usbhsfs.h>
#endif

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <thread>
#include <utility>

#include <dirent.h>
#include <fcntl.h>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace {

constexpr size_t PIECE = 1024 * 1024;
constexpr uint64_t FAT32_LIMIT = 1ull << 32;

constexpr char UNREADABLE[] = "The source could not be read.";
constexpr char UNWRITABLE[] = "The destination could not be written. Check its free space.";
constexpr char NO_ROOM[] = "The destination does not have enough free space.";
constexpr char DRIVE_IS_FAT32[] = "This USB drive is FAT32, which can't hold files of 4 GiB or more. exFAT and NTFS can.";

bool ReadAll(int file, char *data, size_t size) {
  while (size) {
    const ssize_t count = read(file, data, size);
    if (count <= 0) {
      return false;
    }
    data += count;
    size -= (size_t)count;
  }
  return true;
}

bool WriteAll(int file, const char *data, size_t size) {
  while (size) {
    const ssize_t written = write(file, data, size);
    if (written <= 0) {
      return false;
    }
    data += written;
    size -= (size_t)written;
  }
  return true;
}

// Writes on a thread of its own, so that the next piece is read meanwhile.
class Writer {
public:
  explicit Writer(int file) : file_(file), thread_([this] { Work(); }) {}
  ~Writer() { Finish(); }

  // An empty piece. Waits while the destination is behind.
  std::vector<char> Take() {
    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait(lock, [this] { return !free_.empty() || made_ < 4; });
    if (free_.empty()) {
      ++made_;
      return std::vector<char>(PIECE);
    }
    std::vector<char> piece = std::move(free_.back());
    free_.pop_back();
    piece.resize(PIECE);
    return piece;
  }

  // False once a write has failed.
  bool Give(std::vector<char> &&piece) {
    std::lock_guard<std::mutex> lock(mutex_);
    full_.push_back(std::move(piece));
    changed_.notify_all();
    return !failed_;
  }

  bool Finish() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      finished_ = true;
      changed_.notify_all();
    }
    if (thread_.joinable()) {
      thread_.join();
    }
    return !failed_;
  }

private:
  void Work() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
      changed_.wait(lock, [this] { return !full_.empty() || finished_; });
      if (full_.empty()) {
        return;
      }
      std::vector<char> piece = std::move(full_.front());
      full_.pop_front();
      if (!failed_) {
        lock.unlock();
        const bool written = WriteAll(file_, piece.data(), piece.size());
        lock.lock();
        failed_ = !written;
      }
      free_.push_back(std::move(piece));
      changed_.notify_all();
    }
  }

  const int file_;
  std::mutex mutex_;
  std::condition_variable changed_;
  std::deque<std::vector<char>> full_;
  std::vector<std::vector<char>> free_;
  int made_ = 0;
  bool finished_ = false, failed_ = false;
  std::thread thread_;
};

bool OnCard(const std::string &path) { return path.compare(0, 6, "sdmc:/") == 0; }

bool OnFat32Drive([[maybe_unused]] const std::string &path) {
#ifndef __SWITCH2__
  UsbHsFsDevice drive{};
  return path.compare(0, 3, "ums") == 0 && usbHsFsGetDeviceByPath(path.c_str(), &drive) && drive.fs_type <= UsbHsFsDeviceFileSystemType_FAT32;
#else
  return false;
#endif
}

int Create(const std::string &path, uint64_t size) {
  // FAT32 has no files of this size, but Horizon can keep one on the card in pieces and show it as a single file.
  if (size >= FAT32_LIMIT && OnCard(path)) {
    FsFileSystem *card = nullptr;
    char plain[FS_MAX_PATH];
    if (fsdevTranslatePath(path.c_str(), &card, plain) < 0) {
      return -1;
    }
    fsFsDeleteFile(card, plain);
    if (R_FAILED(fsFsCreateFile(card, plain, (s64)size, 0)) && R_FAILED(fsFsCreateFile(card, plain, (s64)size, FsCreateOption_BigFile))) {
      return -1;
    }
    return open(path.c_str(), O_WRONLY);
  }
  return open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
}

std::string Below(const std::string &folder, const std::string &name) {
  return folder.empty() || folder.back() == '/' ? folder + name : folder + "/" + name;
}

} // namespace

bool RenameOver(const std::string &source, const std::string &destination) {
  struct stat info{};
  const std::string backup = destination + ".nx-old";
  const bool existed = stat(destination.c_str(), &info) == 0;
  if (existed) {
    unlink(backup.c_str());
    if (rename(destination.c_str(), backup.c_str()) != 0) {
      return false;
    }
  }
  if (rename(source.c_str(), destination.c_str()) != 0) {
    if (existed) {
      rename(backup.c_str(), destination.c_str());
    }
    return false;
  }
  if (existed) {
    unlink(backup.c_str());
  }
  return true;
}

bool ListFolder(const std::string &path, std::vector<FolderEntry> &entries, const std::atomic_bool *cancel) {
  DIR *folder = opendir(path.c_str());
  if (!folder) {
    return false;
  }
  // readdir() keeps only the type of what the device tells, and has too little room for the longest names of an NTFS drive.
  const devoptab_t *device = devoptab_list[folder->dirData->device];
  _reent *reent = _REENT;
  std::vector<char> name(4096);
  bool complete = false;
  while (!cancel || !cancel->load(std::memory_order_relaxed)) {
    struct stat info{};
    reent->deviceData = device->deviceData;
    reent->_errno = 0;
    if (device->dirnext_r(reent, folder->dirData, name.data(), &info) != 0) {
      complete = reent->_errno == ENOENT;
      break;
    }
    if (std::strcmp(name.data(), ".") && std::strcmp(name.data(), "..")) {
      const bool file = S_ISREG(info.st_mode);
      entries.push_back({name.data(), S_ISDIR(info.st_mode), file, file ? (uint64_t)info.st_size : 0, (int64_t)info.st_mtime});
    }
  }
  closedir(folder);
  return complete;
}

bool RemoveTree(const std::string &path, const std::atomic_bool *cancel) {
  struct stat info{};
  if (lstat(path.c_str(), &info) != 0) {
    return errno == ENOENT;
  }
  if (!S_ISDIR(info.st_mode)) {
    return unlink(path.c_str()) == 0;
  }
  std::vector<FolderEntry> entries;
  if (!ListFolder(path, entries, cancel)) {
    return false;
  }
  for (const FolderEntry &entry : entries) {
    const std::string below = Below(path, entry.name);
    if ((cancel && *cancel) || (entry.folder ? !RemoveTree(below, cancel) : unlink(below.c_str()) != 0)) {
      return false;
    }
  }
  return rmdir(path.c_str()) == 0;
}

std::string FileCopy::Item() {
  std::lock_guard<std::mutex> lock(mutex_);
  return item_;
}

bool FileCopy::Fail(const char *error) {
  if (!*error_) {
    error_ = error;
  }
  return false;
}

bool FileCopy::Measure(const std::string &source, const std::string &below) {
  std::vector<FolderEntry> entries;
  if (!ListFolder(Below(source, below), entries, &cancelled)) {
    return Fail(UNREADABLE);
  }
  for (const FolderEntry &entry : entries) {
    if (below.empty() && !only.empty()) {
      std::string lower = entry.name;
      std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char character) { return (char)std::tolower(character); });
      if (std::find(only.begin(), only.end(), lower) == only.end()) {
        continue;
      }
    }
    const std::string path = Below(below, entry.name);
    if (!entry.folder && !entry.file) {
      return Fail(UNREADABLE);
    }
    total += entry.size;
    found_.push_back({path, entry.folder, entry.size});
    if (entry.folder && !Measure(source, path)) {
      return false;
    }
  }
  return true;
}

bool FileCopy::CopyFile(const std::string &source, const std::string &destination, uint64_t size) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    item_ = source.substr(source.rfind('/') + 1);
  }
  if (size >= FAT32_LIMIT && OnFat32Drive(destination)) {
    return Fail(DRIVE_IS_FAT32);
  }
  const int input = open(source.c_str(), O_RDONLY);
  if (input < 0) {
    return Fail(UNREADABLE);
  }
  const int output = Create(destination, size);
  if (output < 0) {
    close(input);
    return Fail(UNWRITABLE);
  }
  bool readable = true, writable = true;
  if (size <= PIECE) {
    std::vector<char> data((size_t)size);
    readable = ReadAll(input, data.data(), data.size());
    writable = readable && WriteAll(output, data.data(), data.size());
    done += size;
  } else {
    Writer writer(output);
    for (uint64_t left = size; left && readable && writable && !cancelled;) {
      std::vector<char> piece = writer.Take();
      const ssize_t count = read(input, piece.data(), (size_t)std::min<uint64_t>(PIECE, left));
      readable = count > 0;
      if (readable) {
        piece.resize((size_t)count);
        left -= (uint64_t)count;
        done += (uint64_t)count;
        writable = writer.Give(std::move(piece));
      }
    }
    writable &= writer.Finish();
  }
  writable &= cancelled || fsync(output) == 0;
  writable &= close(output) == 0;
  close(input);
  if (readable && writable && !cancelled) {
    return true;
  }
  unlink(destination.c_str());
  return Fail(readable ? UNWRITABLE : UNREADABLE);
}

bool FileCopy::Run(const std::string &source, const std::string &destination) {
  struct stat info{};
  if (stat(source.c_str(), &info) != 0) {
    return Fail(UNREADABLE);
  }
  const bool folder = S_ISDIR(info.st_mode);
  if (!folder) {
    total = (uint64_t)info.st_size;
  } else if (!Measure(source, {})) {
    return false;
  }
  struct statvfs room{};
  const std::string parent = destination.substr(0, destination.rfind('/') + 1);
  if (statvfs(parent.c_str(), &room) == 0 && room.f_frsize && (uint64_t)room.f_bavail * room.f_frsize < total) {
    return Fail(NO_ROOM);
  }
  if (!folder) {
    const std::string partial = destination + ".nx-part";
    if (!CopyFile(source, partial, total)) {
      return false;
    }
    if (RenameOver(partial, destination)) {
      return true;
    }
    unlink(partial.c_str());
    return Fail(UNWRITABLE);
  }
  if (mkdir(destination.c_str(), 0777) != 0) {
    return Fail(UNWRITABLE);
  }
  for (const Found &found : found_) {
    const std::string to = Below(destination, found.path);
    const bool copied = found.folder ? mkdir(to.c_str(), 0777) == 0 || Fail(UNWRITABLE) : CopyFile(Below(source, found.path), to, found.size);
    if (!copied || cancelled) {
      RemoveTree(destination);
      return false;
    }
  }
  return true;
}

#include "live/file.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <span>
#include <string>
#include <system_error>

namespace strikeline {

void FileDescriptor::Close() {
  // After an error, the descriptor is closed all the same.
  if (value_ >= 0) close(value_);
  value_ = -1;
}

void ThrowSystemError(const std::string& what) {
  throw std::system_error(errno, std::generic_category(), what);
}

MappedFile::MappedFile(const std::string& path) {
  const FileDescriptor file(open(path.c_str(), O_RDONLY | O_CLOEXEC));
  struct stat status = {};
  if (!file.is_open() || fstat(file.get(), &status) != 0)
    ThrowSystemError("cannot read " + path);
  const auto size = static_cast<std::size_t>(status.st_size);
  if (size == 0) return;  // mmap refuses it
  void* const start =
      mmap(nullptr, size, PROT_READ, MAP_PRIVATE, file.get(), 0);
  if (start == MAP_FAILED) ThrowSystemError("cannot read " + path);
  bytes_ = {static_cast<std::byte*>(start), size};
}

MappedFile::~MappedFile() {
  if (!bytes_.empty()) munmap(bytes_.data(), bytes_.size());
}

FileDescriptor OpenForWriting(const std::string& path, OpenMode mode) {
  const int flags = O_WRONLY | O_CREAT | O_CLOEXEC |
                    (mode == OpenMode::kReplace ? O_TRUNC : O_APPEND);
  FileDescriptor file(open(path.c_str(), flags, 0644));
  if (!file.is_open()) ThrowSystemError("cannot write " + path);
  return file;
}

void WriteAll(const FileDescriptor& file, std::span<const std::byte> bytes) {
  while (!bytes.empty()) {
    const ssize_t written = write(file.get(), bytes.data(), bytes.size());
    if (written < 0 && errno == EINTR) continue;
    if (written < 0) ThrowSystemError("cannot write to a file");
    bytes = bytes.subspan(static_cast<std::size_t>(written));
  }
}

void RemovePartialEntry(const FileDescriptor& file, std::size_t entry_size) {
  struct stat status = {};
  if (fstat(file.get(), &status) != 0) ThrowSystemError("cannot read a file");
  const auto rest = status.st_size % static_cast<off_t>(entry_size);
  if (rest != 0 && ftruncate(file.get(), status.st_size - rest) != 0)
    ThrowSystemError("cannot shorten a file");
}

}  // namespace strikeline

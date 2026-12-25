#include "live/file.h"

#include <fcntl.h>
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

}  // namespace strikeline

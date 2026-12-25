#ifndef STRIKELINE_LIVE_FILE_H_
#define STRIKELINE_LIVE_FILE_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>

namespace strikeline {

// Owns a file descriptor: an open file or a socket.
class FileDescriptor {
 public:
  FileDescriptor() = default;
  explicit FileDescriptor(int value) : value_(value) {}
  FileDescriptor(FileDescriptor&& other) noexcept
      : value_(std::exchange(other.value_, -1)) {}
  FileDescriptor& operator=(FileDescriptor&& other) noexcept {
    if (this != &other) {
      Close();
      value_ = std::exchange(other.value_, -1);
    }
    return *this;
  }
  FileDescriptor(const FileDescriptor&) = delete;
  FileDescriptor& operator=(const FileDescriptor&) = delete;
  ~FileDescriptor() { Close(); }

  void Close();
  [[nodiscard]] int get() const { return value_; }
  [[nodiscard]] bool is_open() const { return value_ >= 0; }

 private:
  int value_ = -1;
};

// The content of a file, which may be larger than the memory: the system reads
// the parts that are used and forgets them again. The file must not shrink
// meanwhile.
class MappedFile {
 public:
  // Throws std::system_error.
  explicit MappedFile(const std::string& path);
  MappedFile(const MappedFile&) = delete;
  MappedFile& operator=(const MappedFile&) = delete;
  ~MappedFile();

  [[nodiscard]] std::span<const std::byte> bytes() const { return bytes_; }

 private:
  std::span<std::byte> bytes_;
};

// The functions below throw std::system_error.
[[noreturn]] void ThrowSystemError(const std::string& what);
enum class OpenMode : std::uint8_t { kReplace, kAppend };
[[nodiscard]] FileDescriptor OpenForWriting(const std::string& path,
                                            OpenMode mode);
void WriteAll(const FileDescriptor& file, std::span<const std::byte> bytes);
// Removes what follows the last whole entry, if all have `entry_size` bytes.
void RemovePartialEntry(const FileDescriptor& file, std::size_t entry_size);

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_FILE_H_

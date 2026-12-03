// A whole file mapped read-only into memory: the OS reads its pages from disk when they are first touched and can drop
// them again under memory pressure (they are re-read from the file, never written to the page file).
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace airdaw {

class MappedFile {
 public:
  // nullptr if the file cannot be opened or mapped (or is empty).
  static std::shared_ptr<MappedFile> open(const std::string& utf8Path);
  ~MappedFile();
  MappedFile(const MappedFile&) = delete;
  MappedFile& operator=(const MappedFile&) = delete;

  const uint8_t* data() const { return data_; }
  size_t size() const { return size_; }

  // Reads one byte in each page of [from, from + bytes): makes the OS load them now (a read-ahead thread does this
  // so the audio thread rarely waits for the disk). Returns a value only so the reads are not optimised away.
  unsigned touch(size_t from, size_t bytes) const;

 private:
  MappedFile() = default;
  const uint8_t* data_ = nullptr;
  size_t size_ = 0;
};

}  // namespace airdaw

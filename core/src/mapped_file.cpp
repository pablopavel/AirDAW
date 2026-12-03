#include "airdaw/mapped_file.h"
#include <algorithm>
#include <filesystem>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace airdaw {

std::shared_ptr<MappedFile> MappedFile::open(const std::string& utf8Path) {
  std::shared_ptr<MappedFile> m(new MappedFile());
#ifdef _WIN32
  const std::wstring w = std::filesystem::u8path(utf8Path).wstring();
  // Share delete: the file can still be renamed or moved (Save As) while it is mapped.
  HANDLE f = CreateFileW(w.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return nullptr;
  LARGE_INTEGER sz{};
  if (!GetFileSizeEx(f, &sz) || sz.QuadPart <= 0) { CloseHandle(f); return nullptr; }
  HANDLE map = CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
  CloseHandle(f);  // the mapping keeps the file open
  if (!map) return nullptr;
  void* p = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
  CloseHandle(map);  // the view keeps the mapping
  if (!p) return nullptr;
  m->data_ = (const uint8_t*)p; m->size_ = (size_t)sz.QuadPart;
#else
  const int fd = ::open(utf8Path.c_str(), O_RDONLY);
  if (fd < 0) return nullptr;
  struct stat st{};
  if (fstat(fd, &st) != 0 || st.st_size <= 0) { ::close(fd); return nullptr; }
  void* p = mmap(nullptr, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0);
  ::close(fd);  // the mapping keeps the file
  if (p == MAP_FAILED) return nullptr;
  m->data_ = (const uint8_t*)p; m->size_ = (size_t)st.st_size;
#endif
  return m;
}

MappedFile::~MappedFile() {
  if (!data_) return;
#ifdef _WIN32
  UnmapViewOfFile(data_);
#else
  munmap((void*)data_, size_);
#endif
}

unsigned MappedFile::touch(size_t from, size_t bytes) const {
  if (from >= size_) return 0;
  const size_t end = std::min(size_, from + bytes);
  unsigned sum = 0;
  const volatile uint8_t* p = data_;
  for (size_t i = from & ~(size_t)4095; i < end; i += 4096) sum += p[std::max(i, from)];
  return sum;
}

}  // namespace airdaw

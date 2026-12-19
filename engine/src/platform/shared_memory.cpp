#include "platform/shared_memory.h"

#include <stdexcept>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#include <sddl.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace prism::platform {

namespace {
void checkName(const std::string& name) {
  if (name.empty() || name.size() > 200) throw std::runtime_error("Shared memory names must be 1 to 200 characters.");
  for (const char c : name) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
    if (!ok) throw std::runtime_error("Shared memory names may use only letters, digits, '-', '_' and '.'.");
  }
}

#ifdef _WIN32
std::wstring widen(const std::string& text) {
  return std::wstring(text.begin(), text.end());  // names are ASCII (checkName)
}
#endif
}  // namespace

std::string SharedMemory::osName(const std::string& name) {
#ifdef _WIN32
  return "Local\\" + name;
#else
  return "/" + name;
#endif
}

SharedMemory SharedMemory::create(const std::string& name, std::size_t size) {
  checkName(name);
  SharedMemory region;
  region.size_ = size;
  region.owner_ = true;
  region.name_ = name;
#ifdef _WIN32
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;OW)(A;;GA;;;SY)", SDDL_REVISION_1, &descriptor, nullptr)) {
    throw std::runtime_error("Could not build the shared memory access list.");
  }
  SECURITY_ATTRIBUTES attributes{sizeof attributes, descriptor, FALSE};
  const auto size64 = static_cast<unsigned long long>(size);
  HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &attributes, PAGE_READWRITE, static_cast<DWORD>(size64 >> 32),
                                      static_cast<DWORD>(size64 & 0xffffffffu), widen(osName(name)).c_str());
  const DWORD error = GetLastError();
  LocalFree(descriptor);
  if (!mapping) throw std::runtime_error("Could not create shared memory " + name + ".");
  if (error == ERROR_ALREADY_EXISTS) {
    CloseHandle(mapping);
    throw std::runtime_error("Shared memory " + name + " already exists.");
  }
  void* view = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, size);
  if (!view) {
    CloseHandle(mapping);
    throw std::runtime_error("Could not map shared memory " + name + ".");
  }
  region.mapping_ = mapping;
  region.data_ = static_cast<std::uint8_t*>(view);
#else
  const std::string path = osName(name);
  const int fd = shm_open(path.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
  if (fd < 0) throw std::runtime_error("Could not create shared memory " + name + ": " + std::strerror(errno));
  if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
    close(fd);
    shm_unlink(path.c_str());
    throw std::runtime_error("Could not size shared memory " + name + ".");
  }
  void* view = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  close(fd);
  if (view == MAP_FAILED) {
    shm_unlink(path.c_str());
    throw std::runtime_error("Could not map shared memory " + name + ".");
  }
  region.data_ = static_cast<std::uint8_t*>(view);
#endif
  return region;
}

SharedMemory SharedMemory::open(const std::string& name, std::size_t size) {
  checkName(name);
  SharedMemory region;
  region.size_ = size;
  region.name_ = name;
#ifdef _WIN32
  HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, widen(osName(name)).c_str());
  if (!mapping) throw std::runtime_error("Could not open shared memory " + name + ".");
  void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, size);
  if (!view) {
    CloseHandle(mapping);
    throw std::runtime_error("Could not map shared memory " + name + ".");
  }
  region.mapping_ = mapping;
  region.data_ = static_cast<std::uint8_t*>(view);
#else
  const int fd = shm_open(osName(name).c_str(), O_RDONLY, 0);
  if (fd < 0) throw std::runtime_error("Could not open shared memory " + name + ".");
  void* view = mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0);
  close(fd);
  if (view == MAP_FAILED) throw std::runtime_error("Could not map shared memory " + name + ".");
  region.data_ = static_cast<std::uint8_t*>(view);
#endif
  return region;
}

void SharedMemory::release() {
  if (!data_) return;
#ifdef _WIN32
  UnmapViewOfFile(data_);
  CloseHandle(mapping_);
  mapping_ = nullptr;
#else
  munmap(data_, size_);
  if (owner_) shm_unlink(osName(name_).c_str());
#endif
  data_ = nullptr;
}

SharedMemory::~SharedMemory() { release(); }

SharedMemory::SharedMemory(SharedMemory&& other) noexcept { *this = std::move(other); }

SharedMemory& SharedMemory::operator=(SharedMemory&& other) noexcept {
  if (this != &other) {
    release();
    data_ = std::exchange(other.data_, nullptr);
    size_ = other.size_;
    owner_ = other.owner_;
    name_ = std::move(other.name_);
#ifdef _WIN32
    mapping_ = std::exchange(other.mapping_, nullptr);
#endif
  }
  return *this;
}

}  // namespace prism::platform

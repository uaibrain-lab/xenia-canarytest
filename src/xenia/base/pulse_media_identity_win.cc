#include "xenia/base/pulse_media_identity.h"
#include "xenia/base/platform_win.h"

#include <vector>

namespace xe::launcher {
namespace {
struct NativeFile {
  HANDLE handle = INVALID_HANDLE_VALUE;
  ~NativeFile() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
};
struct HashHandles {
  BCRYPT_ALG_HANDLE algorithm = nullptr;
  BCRYPT_HASH_HANDLE hash = nullptr;
  ~HashHandles() {
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
  }
};
}
std::optional<std::array<uint8_t, 32>> HashPulseMediaFile(
    const std::filesystem::path& path) {
  if (!path.is_absolute()) return std::nullopt;
  try {
    NativeFile file;
#if WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)
    file.handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                              nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
#else
    CREATEFILE2_EXTENDED_PARAMETERS parameters{};
    parameters.dwSize = sizeof(parameters);
    parameters.dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
    parameters.dwFileFlags = FILE_FLAG_SEQUENTIAL_SCAN;
    file.handle = CreateFile2(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                              OPEN_EXISTING, &parameters);
#endif
    if (file.handle == INVALID_HANDLE_VALUE ||
        GetFileType(file.handle) != FILE_TYPE_DISK) return std::nullopt;
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file.handle, &length) || length.QuadPart <= 0)
      return std::nullopt;
    HashHandles handles;
    if (BCryptOpenAlgorithmProvider(&handles.algorithm, BCRYPT_SHA256_ALGORITHM,
                                   nullptr, 0) < 0) return std::nullopt;
    ULONG object_size = 0, returned = 0;
    if (BCryptGetProperty(handles.algorithm, BCRYPT_OBJECT_LENGTH,
                          reinterpret_cast<PUCHAR>(&object_size), sizeof(object_size),
                          &returned, 0) < 0 || !object_size ||
        returned != sizeof(object_size)) return std::nullopt;
    // The hash object backing memory must outlive BCryptDestroyHash.
    std::vector<uint8_t> object(object_size);
    struct HashCleanup {
      BCRYPT_HASH_HANDLE& hash;
      ~HashCleanup() { if (hash) { BCryptDestroyHash(hash); hash = nullptr; } }
    } cleanup{handles.hash};
    if (BCryptCreateHash(handles.algorithm, &handles.hash, object.data(),
                         object_size, nullptr, 0, 0) < 0) return std::nullopt;
    std::vector<uint8_t> buffer(1024 * 1024);
    uint64_t total = 0;
    for (;;) {
      DWORD read = 0;
      if (!ReadFile(file.handle, buffer.data(), static_cast<DWORD>(buffer.size()),
                    &read, nullptr)) return std::nullopt;
      if (!read) break;
      if (BCryptHashData(handles.hash, buffer.data(), read, 0) < 0)
        return std::nullopt;
      total += read;
    }
    if (total != static_cast<uint64_t>(length.QuadPart)) return std::nullopt;
    std::array<uint8_t, 32> digest{};
    if (BCryptFinishHash(handles.hash, digest.data(),
                         static_cast<ULONG>(digest.size()), 0) < 0)
      return std::nullopt;
    return digest;
  } catch (...) { return std::nullopt; }
}
}  // namespace xe::launcher

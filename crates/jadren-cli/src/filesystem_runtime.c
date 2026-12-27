/* Private retained-handle Windows upload boundary, accepted decision v1.
 * Actual SDK26100 declarations are mandatory. Caller views are borrowed only
 * for this call. Pool/request memory lives until process termination; unknown
 * ownership, pending requests and failed closes are never reset or replayed.
 * This is an upload sink, not user authorization, journal or power-loss commit.
 */
#define WIN32_LEAN_AND_MEAN
#define WIN32_NO_STATUS
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <winternl.h>

#if !defined(_WIN32) || !defined(_M_X64)
#error filesystem_runtime requires the reviewed Windows x86_64 MSVC target
#endif

#define FS_SIZE(T, N) _Static_assert(sizeof(T) == (N), "SDK sizeof " #T)
#define FS_OFF(T, F, N)                                                        \
  _Static_assert(offsetof(T, F) == (N), "SDK offsetof " #T "." #F)
#define FS_ALIGN(T, N) _Static_assert(_Alignof(T) == (N), "SDK alignment " #T)
FS_SIZE(NTSTATUS, 4);
FS_SIZE(ULONG, 4);
FS_SIZE(DWORD, 4);
FS_SIZE(BOOL, 4);
FS_SIZE(BOOLEAN, 1);
FS_SIZE(WCHAR, 2);
FS_SIZE(HANDLE, 8);
FS_SIZE(size_t, 8);
FS_SIZE(ULONG_PTR, 8);
FS_SIZE(uint64_t, 8);
FS_SIZE(int32_t, 4);
FS_SIZE(UNICODE_STRING, 16);
FS_OFF(UNICODE_STRING, Buffer, 8);
FS_ALIGN(UNICODE_STRING, 8);
FS_SIZE(OBJECT_ATTRIBUTES, 48);
FS_OFF(OBJECT_ATTRIBUTES, RootDirectory, 8);
FS_OFF(OBJECT_ATTRIBUTES, ObjectName, 16);
FS_OFF(OBJECT_ATTRIBUTES, Attributes, 24);
FS_ALIGN(OBJECT_ATTRIBUTES, 8);
FS_SIZE(IO_STATUS_BLOCK, 16);
FS_OFF(IO_STATUS_BLOCK, Status, 0);
FS_OFF(IO_STATUS_BLOCK, Information, 8);
FS_ALIGN(IO_STATUS_BLOCK, 8);
FS_SIZE(FILE_RENAME_INFO, 24);
FS_OFF(FILE_RENAME_INFO, ReplaceIfExists, 0);
FS_OFF(FILE_RENAME_INFO, RootDirectory, 8);
FS_OFF(FILE_RENAME_INFO, FileNameLength, 16);
FS_OFF(FILE_RENAME_INFO, FileName, 20);
FS_ALIGN(FILE_RENAME_INFO, 8);
FS_SIZE(FILE_DISPOSITION_INFO, 1);
FS_OFF(FILE_DISPOSITION_INFO, DeleteFile, 0);
FS_SIZE(FILE_STANDARD_INFO, 24);
FS_OFF(FILE_STANDARD_INFO, EndOfFile, 8);
FS_OFF(FILE_STANDARD_INFO, NumberOfLinks, 16);
FS_OFF(FILE_STANDARD_INFO, DeletePending, 20);
FS_OFF(FILE_STANDARD_INFO, Directory, 21);
FS_ALIGN(FILE_STANDARD_INFO, 8);
FS_SIZE(FILE_ATTRIBUTE_TAG_INFO, 8);
FS_OFF(FILE_ATTRIBUTE_TAG_INFO, ReparseTag, 4);
FS_SIZE(FILE_ID_INFO, 24);
FS_OFF(FILE_ID_INFO, FileId, 8);
FS_SIZE(FILE_ID_128, 16);
FS_ALIGN(FILE_ID_INFO, 8);
FS_SIZE(FILE_INFORMATION_CLASS, 4);
_Static_assert(_Generic(((FILE_RENAME_INFO *)0)->ReplaceIfExists,
                   BOOLEAN: 1,
                   default: 0),
               "SDK rename BOOLEAN type");
_Static_assert(_Generic(((FILE_RENAME_INFO *)0)->RootDirectory,
                   HANDLE: 1,
                   default: 0),
               "SDK rename HANDLE type");
_Static_assert(_Generic(((FILE_RENAME_INFO *)0)->FileNameLength,
                   ULONG: 1,
                   default: 0),
               "SDK rename ULONG type");
_Static_assert(_Generic(((FILE_RENAME_INFO *)0)->FileName[0],
                   WCHAR: 1,
                   default: 0),
               "SDK rename WCHAR type");
_Static_assert(sizeof(((FILE_ID_INFO *)0)->VolumeSerialNumber) == 8,
               "SDK serial64");
_Static_assert(FileStandardInfo == 1 && FileRenameInfo == 3 &&
                   FileDispositionInfo == 4 && FileAttributeTagInfo == 9 &&
                   FileIdInfo == 18,
               "SDK classes");
_Static_assert(FILE_OPEN == 1 && FILE_CREATE == 2 && FILE_OPENED == 1 &&
                   FILE_CREATED == 2,
               "SDK create constants");
_Static_assert(OBJ_DONT_REPARSE == 0x1000 &&
                   FILE_OPEN_REPARSE_POINT == 0x00200000,
               "SDK no-reparse flags");
_Static_assert(GET_MODULE_HANDLE_EX_FLAG_PIN == 1, "SDK process PIN");
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "nonwaiting native guard");

typedef NTSTATUS(NTAPI *FSNtCreate)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES,
                                    PIO_STATUS_BLOCK, PLARGE_INTEGER, ULONG,
                                    ULONG, ULONG, ULONG, PVOID, ULONG);
/* Explicit docs-derived private type; SDK26100 has no NtSet declaration. */
typedef NTSTATUS(NTAPI *FSNtSet)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG,
                                 FILE_INFORMATION_CLASS);
typedef HANDLE(WINAPI *FSCreate)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES,
                                 DWORD, DWORD, HANDLE);
typedef BOOL(WINAPI *FSSetInfo)(HANDLE, FILE_INFO_BY_HANDLE_CLASS, LPVOID,
                                DWORD);
typedef BOOL(WINAPI *FSGetInfo)(HANDLE, FILE_INFO_BY_HANDLE_CLASS, LPVOID,
                                DWORD);
typedef BOOL(WINAPI *FSWrite)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED);
typedef BOOL(WINAPI *FSReadFn)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
typedef BOOL(WINAPI *FSSeekFn)(HANDLE, LARGE_INTEGER, PLARGE_INTEGER, DWORD);
typedef BOOL(WINAPI *FSFlush)(HANDLE);
typedef BOOL(WINAPI *FSClose)(HANDLE);
typedef DWORD(WINAPI *FSDos)(LPCWSTR, LPWSTR, DWORD);
typedef DWORD(WINAPI *FSFinal)(HANDLE, LPWSTR, DWORD, DWORD);
typedef UINT(WINAPI *FSDrive)(LPCWSTR);
typedef BOOL(WINAPI *FSVolume)(HANDLE, LPWSTR, DWORD, LPDWORD, LPDWORD, LPDWORD,
                               LPWSTR, DWORD);
typedef BOOL(WINAPI *FSPin)(DWORD, LPCWSTR, HMODULE *);
typedef UINT(WINAPI *FSSystem)(LPWSTR, UINT);
typedef DWORD(WINAPI *FSModule)(HMODULE, LPWSTR, DWORD);
typedef FARPROC(WINAPI *FSSymbol)(HMODULE, LPCSTR);
#define FS_PROTO(F, T)                                                         \
  _Static_assert(_Generic(&(F), T: 1, default: 0), "SDK prototype " #F)
FS_PROTO(NtCreateFile, FSNtCreate);
FS_PROTO(CreateFileW, FSCreate);
FS_PROTO(SetFileInformationByHandle, FSSetInfo);
FS_PROTO(GetFileInformationByHandleEx, FSGetInfo);
FS_PROTO(WriteFile, FSWrite);
FS_PROTO(ReadFile, FSReadFn);
FS_PROTO(SetFilePointerEx, FSSeekFn);
FS_PROTO(FlushFileBuffers, FSFlush);
FS_PROTO(CloseHandle, FSClose);
FS_PROTO(QueryDosDeviceW, FSDos);
FS_PROTO(GetFinalPathNameByHandleW, FSFinal);
FS_PROTO(GetDriveTypeW, FSDrive);
FS_PROTO(GetVolumeInformationByHandleW, FSVolume);
FS_PROTO(GetModuleHandleExW, FSPin);
FS_PROTO(GetSystemDirectoryW, FSSystem);
FS_PROTO(GetModuleFileNameW, FSModule);
FS_PROTO(GetProcAddress, FSSymbol);

enum { FS_FREE, FS_RESERVED, FS_PUBLIC, FS_HIDDEN, FS_RETIRED };
enum { FS_EMPTY, FS_OWNED, FS_CLOSED, FS_CLOSE_UNKNOWN, FS_UNCONFIRMED };
enum {
  FS_NONE,
  FS_ROOT,
  FS_WRITING,
  FS_SEALED,
  FS_PUBLISHED,
  FS_POISONED,
  FS_PUBLICATION_UNKNOWN,
  FS_ABORTED,
  FS_RELEASED,
  FS_RELEASE_UNKNOWN,
  FS_READING
};
enum {
  FS_OS_ATTEMPT = 1,
  FS_RENAME_CONFIRMED = 2,
  FS_CLEANUP_FAILED = 4,
  FS_RECONCILE = 8,
  FS_DISPOSE_ATTEMPT = 16,
  FS_QUARANTINE = 32,
  FS_IN_FLIGHT = 64
};
enum { FS_NT = 1, FS_WIN32 = 2, FS_LOCAL = 3 };
#define FS_MAXIMUM UINT64_C(1073741824)
#define FS_GENERATION_MAX (UINT64_MAX >> 8)

typedef struct FSCreateRequest {
  HANDLE handle;
  IO_STATUS_BLOCK io;
  OBJECT_ATTRIBUTES object;
  UNICODE_STRING name;
  WCHAR leaf[256];
} FSCreateRequest;
typedef union FSRenameStorage {
  FILE_RENAME_INFO alignment;
  uint8_t bytes[sizeof(FILE_RENAME_INFO) + 144 + sizeof(WCHAR)];
} FSRenameStorage;
FS_ALIGN(FSCreateRequest, 8);
FS_ALIGN(FSRenameStorage, 8);
_Static_assert(sizeof(FSRenameStorage) >= 170, "SDK rename checked tail/NUL");
typedef struct FSHandle {
  HANDLE value;
  FILE_ID_INFO identity;
  uint8_t ownership;
} FSHandle;
typedef struct FSRoot {
  uint64_t generation;
  uint32_t references;
  uint8_t mode, state, flags, count;
  uint8_t expected[40];
  FSHandle chain[17];
  FSCreateRequest request;
  WCHAR mapping[1024], mapping_check[1024], final_path[1024];
  DWORD mapping_length;
} FSRoot;
typedef struct FSUpload {
  uint64_t generation, maximum, total;
  uint8_t mode, state, flags, root_index, confirmed_new, disposal_confirmed,
      publication_attempted;
  FSHandle file;
  FSCreateRequest request;
  FSRenameStorage rename;
  IO_STATUS_BLOCK rename_io;
} FSUpload;
typedef struct FSReader {
  uint64_t generation, size;
  uint8_t mode, state, flags, root_index, count;
  FSHandle directories[15];
  FSHandle file;
  FSCreateRequest request;
  uint8_t staging[65536];
} FSReader;
typedef struct FSResult {
  uint8_t api, state, domain, operation, cleanup_domain, cleanup_operation,
      flags;
  uint32_t code, cleanup_code;
} FSResult;
typedef struct FSView {
  const uint8_t *pointer;
  uint64_t length;
  uint8_t write;
} FSView;

static FSRoot fs_roots[4];
static FSUpload fs_uploads[8];
static FSReader fs_readers[8];
static _Atomic uint32_t fs_guard;
static uint8_t fs_provider_state;
static FSResult fs_provider_error;
static FSNtCreate fs_nt_create;
static FSNtSet fs_nt_set;
static WCHAR fs_provider_requested[512], fs_provider_observed[512];

/* Private same-TU probes may inspect counters/faults; no release symbol or
 * configuration can enable this section. Production builds do not define it. */
#if defined(JADREN_FILESYSTEM_TESTS)
static uint64_t fs_test_os_calls[19];
static uint32_t fs_test_fault_operation, fs_test_fault_occurrence,
    fs_test_fault_kind;
static uint32_t fs_test_second_fault_operation, fs_test_second_fault_occurrence,
    fs_test_second_fault_kind;
#endif

static void fs_zero(void *memory, size_t count) {
  volatile uint8_t *bytes = memory;
  for (size_t i = 0; i < count; ++i)
    bytes[i] = 0;
}
static void fs_copy(void *target, const void *source, size_t count) {
  uint8_t *out = target;
  const uint8_t *in = source;
  for (size_t i = 0; i < count; ++i)
    out[i] = in[i];
}
static int fs_same(const void *a, const void *b, size_t count) {
  const uint8_t *left = a, *right = b;
  for (size_t i = 0; i < count; ++i)
    if (left[i] != right[i])
      return 0;
  return 1;
}
static uint64_t fs_be64(const uint8_t *bytes) {
  uint64_t value = 0;
  for (size_t i = 0; i < 8; ++i)
    value = (value << 8) | bytes[i];
  return value;
}
static void fs_put64(uint8_t *bytes, uint64_t value) {
  for (size_t i = 0; i < 8; ++i)
    bytes[7 - i] = (uint8_t)(value >> (i * 8));
}
static void fs_put32(uint8_t *bytes, uint32_t value) {
  for (size_t i = 0; i < 4; ++i)
    bytes[3 - i] = (uint8_t)(value >> (i * 8));
}
static int fs_range(const uint8_t *pointer, uint64_t length) {
  return length == 0 ||
         (pointer != NULL &&
          (uintptr_t)pointer <= UINTPTR_MAX - (uintptr_t)(length - 1));
}
static int fs_shape(const FSView *views, size_t count) {
  for (size_t i = 0; i < count; ++i)
    if (!fs_range(views[i].pointer, views[i].length))
      return 0;
  for (size_t i = 0; i < count; ++i)
    for (size_t j = i + 1; j < count; ++j) {
      if (!(views[i].write || views[j].write) || !views[i].length ||
          !views[j].length)
        continue;
      uintptr_t a = (uintptr_t)views[i].pointer,
                b = (uintptr_t)views[j].pointer;
      if (a <= b + (uintptr_t)(views[j].length - 1) &&
          b <= a + (uintptr_t)(views[i].length - 1))
        return 0;
    }
  return 1;
}
static void fs_view(FSView *view, const uint8_t *pointer, uint64_t length,
                    uint8_t write) {
  view->pointer = pointer;
  view->length = length;
  view->write = write;
}
static void fs_result(FSResult *result, uint8_t api) {
  fs_zero(result, sizeof(*result));
  result->api = api;
}
static int fs_enter(void) {
  uint32_t expected = 0;
  return atomic_compare_exchange_strong_explicit(
      &fs_guard, &expected, 1, memory_order_acquire, memory_order_relaxed);
}
static void fs_diagnostic(FSResult *result, uint8_t *diagnostic) {
  uint8_t bytes[24];
  fs_zero(bytes, sizeof(bytes));
  bytes[0] = 'F';
  bytes[1] = 'S';
  bytes[2] = 'D';
  bytes[3] = '1';
  bytes[4] = result->api;
  bytes[5] = result->state;
  bytes[6] = result->domain;
  bytes[7] = result->operation;
  fs_put32(bytes + 8, result->code);
  bytes[12] = result->cleanup_domain;
  bytes[13] = result->cleanup_operation;
  bytes[14] = result->flags;
  fs_put32(bytes + 16, result->cleanup_code);
  fs_copy(diagnostic, bytes, sizeof(bytes));
}
static int32_t fs_finish(FSResult *result, uint8_t *diagnostic,
                         int32_t status) {
  fs_diagnostic(result, diagnostic);
  atomic_store_explicit(&fs_guard, 0, memory_order_release);
  return status;
}
static int32_t fs_publish_token(FSResult *result, uint8_t *diagnostic,
                                uint8_t *output, uint64_t token) {
  fs_diagnostic(result, diagnostic);
  fs_put64(output, token);
  atomic_store_explicit(&fs_guard, 0, memory_order_release);
  return 0;
}
static void fs_error(FSResult *result, uint8_t domain, uint8_t operation,
                     uint32_t code) {
  result->domain = domain;
  result->operation = operation;
  result->code = code;
}
static void fs_os(FSResult *result, uint8_t operation) {
  result->flags |= FS_OS_ATTEMPT;
#if defined(JADREN_FILESYSTEM_TESTS)
  ++fs_test_os_calls[operation];
#else
  (void)operation;
#endif
}
static int fs_fault(uint8_t operation, uint32_t kind) {
#if defined(JADREN_FILESYSTEM_TESTS)
  return (fs_test_fault_operation == operation && fs_test_fault_kind == kind &&
          (fs_test_fault_occurrence == 0 ||
           fs_test_os_calls[operation] == fs_test_fault_occurrence)) ||
         (fs_test_second_fault_operation == operation &&
          fs_test_second_fault_kind == kind &&
          (fs_test_second_fault_occurrence == 0 ||
           fs_test_os_calls[operation] == fs_test_second_fault_occurrence));
#else
  (void)operation;
  (void)kind;
  return 0;
#endif
}
static int fs_close(HANDLE handle, FSResult *result) {
  fs_os(result, 12);
  if (fs_fault(12, 1)) {
    SetLastError(ERROR_INVALID_HANDLE);
    return 0;
  }
  return CloseHandle(handle) != FALSE;
}
static int fs_dispose(HANDLE handle, FSResult *result) {
  FILE_DISPOSITION_INFO info;
  info.DeleteFile = TRUE;
  fs_os(result, 11);
  if (fs_fault(11, 1)) {
    SetLastError(ERROR_ACCESS_DENIED);
    return 0;
  }
  return SetFileInformationByHandle(handle, FileDispositionInfo, &info,
                                    sizeof(info)) != FALSE;
}
static WCHAR fs_fold(WCHAR value) {
  return value >= L'A' && value <= L'Z' ? (WCHAR)(value + (L'a' - L'A'))
                                        : value;
}
static int fs_wsame(const WCHAR *a, const WCHAR *b, size_t count) {
  for (size_t i = 0; i < count; ++i)
    if (fs_fold(a[i]) != fs_fold(b[i]))
      return 0;
  return 1;
}
static int fs_provider(FSResult *result) {
  if (fs_provider_state == 1)
    return 1;
  if (fs_provider_state == 2) {
    fs_error(result, fs_provider_error.domain, fs_provider_error.operation,
             fs_provider_error.code);
    return 0;
  }
  fs_provider_state = 2;
  for (size_t i = 0; i < 512; ++i)
    fs_provider_requested[i] = fs_provider_observed[i] = (WCHAR)0xffff;
  fs_os(result, 14);
  UINT count = GetSystemDirectoryW(fs_provider_requested, 512);
  if (!count || count >= 512) {
    fs_error(result, FS_WIN32, 14, GetLastError());
    goto unavailable;
  }
  if (fs_provider_requested[count] != 0 || count < 3 ||
      fs_fold(fs_provider_requested[0]) < L'a' ||
      fs_fold(fs_provider_requested[0]) > L'z' ||
      fs_provider_requested[1] != L':' || fs_provider_requested[2] != L'\\' ||
      count + 11 > 512) {
    fs_error(result, FS_LOCAL, 14, 9);
    goto unavailable;
  }
  static const WCHAR suffix[] = L"\\ntdll.dll";
  fs_copy(fs_provider_requested + count, suffix, sizeof(suffix));
  count += 10;
  HMODULE module = NULL;
  fs_os(result, 13);
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN, fs_provider_requested,
                          &module)) {
    fs_error(result, FS_WIN32, 13, GetLastError());
    goto unavailable;
  }
  if (!module) {
    fs_error(result, FS_LOCAL, 13, 9);
    goto unavailable;
  }
  fs_os(result, 15);
  DWORD observed = GetModuleFileNameW(module, fs_provider_observed, 512);
  if (!observed || observed >= 512) {
    fs_error(result, FS_WIN32, 15, GetLastError());
    goto unavailable;
  }
  if (observed != count || fs_provider_observed[observed] != 0 ||
      !fs_wsame(fs_provider_requested, fs_provider_observed, count)) {
    fs_error(result, FS_LOCAL, 15, 9);
    goto unavailable;
  }
  fs_os(result, 16);
  FARPROC create = GetProcAddress(module, "NtCreateFile");
  if (!create) {
    fs_error(result, FS_WIN32, 16, GetLastError());
    goto unavailable;
  }
  fs_os(result, 16);
  FARPROC set = GetProcAddress(module, "NtSetInformationFile");
  if (!set) {
    fs_error(result, FS_WIN32, 16, GetLastError());
    goto unavailable;
  }
  fs_nt_create = (FSNtCreate)create;
  fs_nt_set = (FSNtSet)set;
  fs_provider_state = 1;
  return 1;
unavailable:
  fs_provider_error.domain = result->domain;
  fs_provider_error.operation = result->operation;
  fs_provider_error.code = result->code;
  return 0;
}

/* Bounded pure UTF8 conversion and DOS component grammar precede all OS work.
 */
static int fs_decode(const uint8_t *input, uint64_t length, WCHAR *output,
                     size_t *units) {
  size_t at = 0;
  uint64_t cursor = 0;
  while (cursor < length) {
    uint32_t scalar = input[cursor++], extra = 0, minimum = 0;
    if (scalar >= 0x80) {
      if (scalar >= 0xc2 && scalar <= 0xdf) {
        scalar &= 0x1f;
        extra = 1;
        minimum = 0x80;
      } else if (scalar >= 0xe0 && scalar <= 0xef) {
        scalar &= 0x0f;
        extra = 2;
        minimum = 0x800;
      } else if (scalar >= 0xf0 && scalar <= 0xf4) {
        scalar &= 7;
        extra = 3;
        minimum = 0x10000;
      } else
        return 0;
      if (extra > length - cursor)
        return 0;
      for (uint32_t i = 0; i < extra; ++i) {
        uint32_t next = input[cursor++];
        if (next < 0x80 || next > 0xbf)
          return 0;
        scalar = (scalar << 6) | (next & 0x3f);
      }
      if (scalar < minimum || scalar > 0x10ffff ||
          (scalar >= 0xd800 && scalar <= 0xdfff))
        return 0;
    }
    size_t required = scalar > 0xffff ? 2 : 1;
    if (required > 511 - at)
      return 0;
    if (required == 2) {
      scalar -= 0x10000;
      output[at++] = (WCHAR)(0xd800 + (scalar >> 10));
      output[at++] = (WCHAR)(0xdc00 + (scalar & 1023));
    } else
      output[at++] = (WCHAR)scalar;
  }
  output[at] = 0;
  *units = at;
  return 1;
}
static int fs_ascii_stem(const WCHAR *input, size_t length, const char *stem) {
  size_t i = 0;
  while (stem[i]) {
    if (i >= length || fs_fold(input[i]) != (WCHAR)stem[i])
      return 0;
    ++i;
  }
  return i == length;
}
static int fs_component(const WCHAR *input, size_t length) {
  if (!length || length > 255 || input[length - 1] == L'.' ||
      input[length - 1] == L' ')
    return 0;
  size_t stem = length;
  for (size_t i = 0; i < length; ++i) {
    WCHAR c = input[i];
    if (c < 32 || c == 127 || c == L'/' || c == L':' || c == L'*' ||
        c == L'?' || c == L'"' || c == L'<' || c == L'>' || c == L'|' ||
        c == L'\\')
      return 0;
    if (c == L'.' && stem == length)
      stem = i;
  }
  if (fs_ascii_stem(input, stem, "con") || fs_ascii_stem(input, stem, "prn") ||
      fs_ascii_stem(input, stem, "aux") || fs_ascii_stem(input, stem, "nul") ||
      fs_ascii_stem(input, stem, "conin$") ||
      fs_ascii_stem(input, stem, "conout$"))
    return 0;
  if (stem == 4 &&
      (fs_ascii_stem(input, 3, "com") || fs_ascii_stem(input, 3, "lpt"))) {
    WCHAR digit = input[3];
    if ((digit >= L'1' && digit <= L'9') || digit == 0xb9 || digit == 0xb2 ||
        digit == 0xb3)
      return 0;
  }
  return 1;
}
static int fs_root_grammar(const WCHAR *path, size_t units, uint16_t *starts,
                           uint16_t *lengths, uint8_t *count) {
  if (units < 4 || path[0] < L'A' || path[0] > L'Z' || path[1] != L':' ||
      path[2] != L'\\')
    return 0;
  size_t first = 3;
  *count = 0;
  for (size_t i = 3; i <= units; ++i)
    if (i == units || path[i] == L'\\') {
      if (*count == 16 || !fs_component(path + first, i - first))
        return 0;
      starts[*count] = (uint16_t)first;
      lengths[*count] = (uint16_t)(i - first);
      ++*count;
      first = i + 1;
    }
  return 1;
}
static int fs_relative_grammar(const WCHAR *path, size_t units,
                               uint16_t *starts, uint16_t *lengths,
                               uint8_t *count) {
  if (!units || units > 511)
    return 0;
  size_t first = 0;
  *count = 0;
  for (size_t i = 0; i <= units; ++i)
    if (i == units || path[i] == L'/') {
      size_t length = i - first;
      if (*count == 16 || !fs_component(path + first, length))
        return 0;
      for (size_t j = first; j < i; ++j)
        if (path[j] == L'%')
          return 0;
      starts[*count] = (uint16_t)first;
      lengths[*count] = (uint16_t)length;
      ++*count;
      first = i + 1;
    }
  return 1;
}
static int fs_name(const uint8_t *input, uint64_t length, int temporary) {
  uint64_t exact = temporary ? 73 : 72;
  if (length != exact)
    return 0;
  const char *prefix = temporary ? "tmp-" : "obj-",
             *suffix = temporary ? ".part" : ".bin";
  for (size_t i = 0; i < 4; ++i)
    if (input[i] != (uint8_t)prefix[i])
      return 0;
  for (size_t i = 4; i < 68; ++i)
    if (!((input[i] >= '0' && input[i] <= '9') ||
          (input[i] >= 'a' && input[i] <= 'f')))
      return 0;
  for (size_t i = 68; i < exact; ++i)
    if (input[i] != (uint8_t)suffix[i - 68])
      return 0;
  return 1;
}
static int fs_directory(HANDLE handle, FILE_ID_INFO *identity,
                        FSResult *result) {
  FILE_ATTRIBUTE_TAG_INFO tag;
  FILE_STANDARD_INFO standard;
  fs_os(result, 7);
  if (!GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &tag,
                                    sizeof(tag))) {
    fs_error(result, FS_WIN32, 7, GetLastError());
    return -3;
  }
  fs_os(result, 7);
  if (!GetFileInformationByHandleEx(handle, FileStandardInfo, &standard,
                                    sizeof(standard))) {
    fs_error(result, FS_WIN32, 7, GetLastError());
    return -3;
  }
  fs_os(result, 7);
  if (!GetFileInformationByHandleEx(handle, FileIdInfo, identity,
                                    sizeof(*identity))) {
    fs_error(result, FS_WIN32, 7, GetLastError());
    return -3;
  }
#if defined(JADREN_FILESYSTEM_TESTS)
  if (fs_fault(7, 3))
    identity->FileId.Identifier[0] ^= 1;
  if (fs_fault(7, 4))
    standard.DeletePending = TRUE;
#endif
  if ((tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
      !standard.Directory || standard.DeletePending) {
    fs_error(result, FS_LOCAL, 0, 6);
    return -11;
  }
  return 0;
}
static int fs_file(FSUpload *upload, FILE_ID_INFO *identity, FSResult *result,
                   uint64_t length) {
  FILE_ATTRIBUTE_TAG_INFO tag;
  FILE_STANDARD_INFO standard;
  fs_os(result, 7);
#if defined(JADREN_FILESYSTEM_TESTS)
  if (fs_fault(7, 1)) {
    fs_error(result, FS_WIN32, 7, ERROR_ACCESS_DENIED);
    return -3;
  }
#endif
  if (!GetFileInformationByHandleEx(upload->file.value, FileAttributeTagInfo,
                                    &tag, sizeof(tag))) {
    fs_error(result, FS_WIN32, 7, GetLastError());
    return -3;
  }
  fs_os(result, 7);
  if (!GetFileInformationByHandleEx(upload->file.value, FileStandardInfo,
                                    &standard, sizeof(standard))) {
    fs_error(result, FS_WIN32, 7, GetLastError());
    return -3;
  }
  fs_os(result, 7);
  if (!GetFileInformationByHandleEx(upload->file.value, FileIdInfo, identity,
                                    sizeof(*identity))) {
    fs_error(result, FS_WIN32, 7, GetLastError());
    return -3;
  }
#if defined(JADREN_FILESYSTEM_TESTS)
  if (fs_fault(7, 3))
    identity->FileId.Identifier[0] ^= 1;
#endif
  if ((tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
      standard.Directory || standard.DeletePending ||
      standard.NumberOfLinks != 1 || standard.EndOfFile.QuadPart < 0 ||
      (uint64_t)standard.EndOfFile.QuadPart != length ||
      identity->VolumeSerialNumber !=
          fs_be64(fs_roots[upload->root_index].expected)) {
    fs_error(result, FS_LOCAL, 0, 6);
    return -11;
  }
  return 0;
}
static int fs_identity_equal(const FILE_ID_INFO *a, const FILE_ID_INFO *b) {
  return a->VolumeSerialNumber == b->VolumeSerialNumber &&
         fs_same(&a->FileId, &b->FileId, 16);
}
static int fs_root_valid(FSRoot *root, FSResult *result) {
  FILE_ID_INFO id;
  for (size_t i = 0; i < root->count; ++i) {
    int status = fs_directory(root->chain[i].value, &id, result);
    if (status)
      return status;
    if (!fs_identity_equal(&id, &root->chain[i].identity)) {
      fs_error(result, FS_LOCAL, 0, 6);
      return -11;
    }
  }
  return 0;
}
static void fs_secondary(FSResult *result, uint8_t operation, uint32_t code);
static int fs_read_file_info(HANDLE handle, FSRoot *root,
                             FILE_ID_INFO *identity, uint64_t *size,
                             FSResult *result) {
  FILE_ATTRIBUTE_TAG_INFO tag;
  FILE_STANDARD_INFO standard;
  fs_os(result, 7);
#if defined(JADREN_FILESYSTEM_TESTS)
  if (fs_fault(7, 1)) {
    SetLastError(ERROR_ACCESS_DENIED);
    fs_error(result, FS_WIN32, 7, GetLastError());
    return -3;
  }
#endif
  if (!GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &tag,
                                    sizeof(tag))) {
    fs_error(result, FS_WIN32, 7, GetLastError());
    return -3;
  }
  fs_os(result, 7);
  if (!GetFileInformationByHandleEx(handle, FileStandardInfo, &standard,
                                    sizeof(standard))) {
    fs_error(result, FS_WIN32, 7, GetLastError());
    return -3;
  }
  fs_os(result, 7);
  if (!GetFileInformationByHandleEx(handle, FileIdInfo, identity,
                                    sizeof(*identity))) {
    fs_error(result, FS_WIN32, 7, GetLastError());
    return -3;
  }
#if defined(JADREN_FILESYSTEM_TESTS)
  if (fs_fault(7, 3))
    identity->FileId.Identifier[0] ^= 1;
  if (fs_fault(7, 4))
    standard.DeletePending = TRUE;
#endif
  if ((tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
      standard.Directory || standard.DeletePending ||
      standard.NumberOfLinks != 1 || standard.EndOfFile.QuadPart < 0 ||
      identity->VolumeSerialNumber != fs_be64(root->expected)) {
    fs_error(result, FS_LOCAL, 0, 6);
    return -11;
  }
  *size = (uint64_t)standard.EndOfFile.QuadPart;
  return 0;
}
static int fs_reader_valid(FSReader *reader, FSRoot *root, FSResult *result) {
  FILE_ID_INFO identity;
  uint64_t size = 0;
  int status = fs_root_valid(root, result);
  if (status)
    return status;
  for (size_t i = 0; i < reader->count; ++i) {
    status = fs_directory(reader->directories[i].value, &identity, result);
    if (status)
      return status;
    if (!fs_identity_equal(&identity, &reader->directories[i].identity)) {
      fs_error(result, FS_LOCAL, 0, 6);
      return -11;
    }
  }
  status =
      fs_read_file_info(reader->file.value, root, &identity, &size, result);
  if (status)
    return status;
  if (!fs_identity_equal(&identity, &reader->file.identity) ||
      size != reader->size) {
    fs_error(result, FS_LOCAL, 0, 6);
    return -11;
  }
  return 0;
}
static void fs_reader_cleanup(FSReader *reader, FSResult *result) {
  if (reader->file.ownership == FS_OWNED) {
    if (!fs_close(reader->file.value, result)) {
      uint32_t error = GetLastError();
      reader->file.ownership = FS_CLOSE_UNKNOWN;
      reader->mode = FS_RETIRED;
      reader->state = FS_RELEASE_UNKNOWN;
      reader->flags |= FS_CLEANUP_FAILED | FS_RECONCILE | FS_QUARANTINE;
      fs_secondary(result, 12, error);
      return;
    }
    reader->file.ownership = FS_CLOSED;
  }
  for (size_t cursor = reader->count; cursor; --cursor) {
    FSHandle *directory = &reader->directories[cursor - 1];
    if (directory->ownership != FS_OWNED)
      continue;
    if (!fs_close(directory->value, result)) {
      uint32_t error = GetLastError();
      directory->ownership = FS_CLOSE_UNKNOWN;
      reader->mode = FS_RETIRED;
      reader->state = FS_RELEASE_UNKNOWN;
      reader->flags |= FS_CLEANUP_FAILED | FS_RECONCILE | FS_QUARANTINE;
      fs_secondary(result, 12, error);
      return;
    }
    directory->ownership = FS_CLOSED;
  }
  --fs_roots[reader->root_index].references;
  reader->mode = FS_FREE;
  reader->state = FS_RELEASED;
}
static int fs_reader_free(void) {
  for (size_t i = 0; i < 8; ++i)
    if (fs_readers[i].mode == FS_FREE) {
      if (fs_readers[i].generation == FS_GENERATION_MAX)
        fs_readers[i].mode = FS_RETIRED;
      else
        return (int)i;
    }
  return -1;
}
static FSReader *fs_reader_token(uint64_t token) {
  uint64_t slot = token & 255, generation = token >> 8;
  if (!generation || slot < 13 || slot > 20)
    return NULL;
  FSReader *reader = &fs_readers[slot - 13];
  return reader->mode == FS_PUBLIC && reader->generation == generation ? reader
                                                                       : NULL;
}
static void fs_result_reader(FSResult *result, FSReader *reader) {
  result->state = reader->state;
  result->flags |= reader->flags;
}
static void fs_prepare(FSCreateRequest *request, HANDLE parent,
                       const WCHAR *leaf, size_t count) {
  fs_zero(request, sizeof(*request));
  fs_copy(request->leaf, leaf, count * sizeof(WCHAR));
  request->leaf[count] = 0;
  request->name.Buffer = request->leaf;
  request->name.Length = (USHORT)(count * sizeof(WCHAR));
  request->name.MaximumLength = (USHORT)((count + 1) * sizeof(WCHAR));
  request->object.Length = sizeof(request->object);
  request->object.RootDirectory = parent;
  request->object.ObjectName = &request->name;
  request->object.Attributes = OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE;
}
static NTSTATUS fs_create_request(FSCreateRequest *request, int directory,
                                  ULONG disposition, FSResult *result) {
  ACCESS_MASK access =
      directory ? FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE
                : GENERIC_WRITE | DELETE | FILE_READ_ATTRIBUTES | SYNCHRONIZE;
  ULONG options = FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT |
                  (directory ? FILE_DIRECTORY_FILE : FILE_NON_DIRECTORY_FILE);
  fs_os(result, 2);
  if (fs_fault(2, 2))
    return STATUS_PENDING;
  return fs_nt_create(&request->handle, access, &request->object, &request->io,
                      NULL, FILE_ATTRIBUTE_NORMAL,
                      directory ? FILE_SHARE_READ | FILE_SHARE_WRITE : 0,
                      disposition, options, NULL, 0);
}
static NTSTATUS fs_read_create_request(FSCreateRequest *request, int directory,
                                       FSResult *result) {
  ACCESS_MASK access =
      directory ? FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE
                : FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE;
  ULONG options = FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT |
                  (directory ? FILE_DIRECTORY_FILE : FILE_NON_DIRECTORY_FILE);
  fs_os(result, 2);
#if defined(JADREN_FILESYSTEM_TESTS)
  if (fs_fault(2, 1))
    return STATUS_ACCESS_DENIED;
#endif
  return fs_nt_create(&request->handle, access, &request->object, &request->io,
                      NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                      options, NULL, 0);
}
static void fs_secondary(FSResult *result, uint8_t operation, uint32_t code) {
  if (!result->cleanup_domain) {
    result->cleanup_domain = FS_WIN32;
    result->cleanup_operation = operation;
    result->cleanup_code = code;
  }
}
static void fs_root_cleanup(FSRoot *root, FSResult *result) {
  for (size_t cursor = root->count; cursor; --cursor) {
    FSHandle *item = &root->chain[cursor - 1];
    if (item->ownership != FS_OWNED)
      continue;
    if (!fs_close(item->value, result)) {
      uint32_t error = GetLastError();
      item->ownership = FS_CLOSE_UNKNOWN;
      root->mode = FS_RETIRED;
      root->state = FS_RELEASE_UNKNOWN;
      root->flags |= FS_CLEANUP_FAILED | FS_RECONCILE | FS_QUARANTINE;
      fs_secondary(result, 12, error);
      return;
    }
    item->ownership = FS_CLOSED;
  }
  root->mode = FS_FREE;
  root->state = FS_RELEASED;
}
static void fs_upload_cleanup(FSUpload *upload, FSResult *result) {
  if (upload->file.ownership == FS_OWNED) {
    if (upload->confirmed_new) {
      upload->flags |= FS_DISPOSE_ATTEMPT;
      if (!fs_dispose(upload->file.value, result)) {
        uint32_t error = GetLastError();
        upload->mode = FS_HIDDEN;
        upload->state = FS_POISONED;
        upload->flags |= FS_CLEANUP_FAILED | FS_RECONCILE | FS_QUARANTINE;
        fs_secondary(result, 11, error);
        return;
      }
      upload->disposal_confirmed = 1;
    }
    if (!fs_close(upload->file.value, result)) {
      uint32_t error = GetLastError();
      upload->file.ownership = FS_CLOSE_UNKNOWN;
      upload->mode = FS_RETIRED;
      upload->state = FS_RELEASE_UNKNOWN;
      upload->flags |= FS_CLEANUP_FAILED | FS_RECONCILE | FS_QUARANTINE;
      fs_secondary(result, 12, error);
      return;
    }
    upload->file.ownership = FS_CLOSED;
  }
  --fs_roots[upload->root_index].references;
  upload->mode = FS_FREE;
  upload->state = FS_RELEASED;
}
static int fs_root_free(void) {
  for (size_t i = 0; i < 4; ++i)
    if (fs_roots[i].mode == FS_FREE) {
      if (fs_roots[i].generation == FS_GENERATION_MAX)
        fs_roots[i].mode = FS_RETIRED;
      else
        return (int)i;
    }
  return -1;
}
static int fs_upload_free(void) {
  for (size_t i = 0; i < 8; ++i)
    if (fs_uploads[i].mode == FS_FREE) {
      if (fs_uploads[i].generation == FS_GENERATION_MAX)
        fs_uploads[i].mode = FS_RETIRED;
      else
        return (int)i;
    }
  return -1;
}
static FSRoot *fs_root_token(uint64_t token) {
  uint64_t slot = token & 255, generation = token >> 8;
  if (!generation || slot < 1 || slot > 4)
    return NULL;
  FSRoot *root = &fs_roots[slot - 1];
  return root->mode == FS_PUBLIC && root->generation == generation ? root
                                                                   : NULL;
}
static FSUpload *fs_upload_token(uint64_t token) {
  uint64_t slot = token & 255, generation = token >> 8;
  if (!generation || slot < 5 || slot > 12)
    return NULL;
  FSUpload *upload = &fs_uploads[slot - 5];
  return upload->mode == FS_PUBLIC && upload->generation == generation ? upload
                                                                       : NULL;
}
static int fs_mapping(FSRoot *root, const WCHAR *device, int repeated,
                      FSResult *result) {
  WCHAR *buffer = repeated ? root->mapping_check : root->mapping;
  for (size_t i = 0; i < 1024; ++i)
    buffer[i] = (WCHAR)0xffff;
  fs_os(result, 3);
  DWORD length = QueryDosDeviceW(device, buffer, 1024);
  if (!length) {
    fs_error(result, FS_WIN32, 3, GetLastError());
    return -3;
  }
  if (length < 2 || length >= 1024 || buffer[length - 1] ||
      buffer[length - 2]) {
    fs_error(result, FS_LOCAL, 0, 6);
    return -11;
  }
  size_t first = 0;
  while (first < length && buffer[first])
    ++first;
  static const WCHAR prefix[] = L"\\Device\\HarddiskVolume";
  size_t prefix_length = sizeof(prefix) / sizeof(WCHAR) - 1;
  if (first <= prefix_length || first > prefix_length + 10 ||
      !fs_same(buffer, prefix, prefix_length * sizeof(WCHAR))) {
    fs_error(result, FS_LOCAL, 0, 6);
    return -11;
  }
  for (size_t i = prefix_length; i < first; ++i)
    if (buffer[i] < L'0' || buffer[i] > L'9') {
      fs_error(result, FS_LOCAL, 0, 6);
      return -11;
    }
  size_t cursor = first + 1;
  while (cursor < length - 1) {
    if (!buffer[cursor]) {
      fs_error(result, FS_LOCAL, 0, 6);
      return -11;
    }
    while (cursor < length && buffer[cursor])
      ++cursor;
    if (cursor >= length - 1) {
      fs_error(result, FS_LOCAL, 0, 6);
      return -11;
    }
    ++cursor;
  }
  if (cursor != length - 1) {
    fs_error(result, FS_LOCAL, 0, 6);
    return -11;
  }
  if (repeated) {
    if (root->mapping_length != length ||
        !fs_same(root->mapping, buffer, length * sizeof(WCHAR))) {
      fs_error(result, FS_LOCAL, 0, 6);
      return -11;
    }
  } else
    root->mapping_length = length;
  return 0;
}
static void fs_result_root(FSResult *result, FSRoot *root) {
  result->state = root->state;
  result->flags |= root->flags;
}
static void fs_result_upload(FSResult *result, FSUpload *upload) {
  result->state = upload->state;
  result->flags |= upload->flags;
}
static int32_t fs_bad_token(FSResult *result, uint8_t *diagnostic) {
  fs_error(result, FS_LOCAL, 0, 1);
  return fs_finish(result, diagnostic, -2);
}

int32_t filesystem_root_open_exact(const uint8_t *path, uint64_t path_length,
                                   const uint8_t *expected,
                                   uint64_t expected_length, uint8_t *root_out,
                                   uint64_t root_length, uint8_t *diagnostic,
                                   uint64_t diagnostic_length) {
  FSView views[4];
  fs_view(views, path, path_length, 0);
  fs_view(views + 1, expected, expected_length, 0);
  fs_view(views + 2, root_out, root_length, 1);
  fs_view(views + 3, diagnostic, diagnostic_length, 1);
  WCHAR decoded[512];
  size_t units = 0;
  uint16_t starts[16], lengths[16];
  uint8_t components = 0;
  if (path_length < 4 || path_length > 2048 || expected_length != 40 ||
      root_length != 8 || diagnostic_length != 24 || !fs_shape(views, 4) ||
      !fs_decode(path, path_length, decoded, &units) ||
      !fs_root_grammar(decoded, units, starts, lengths, &components))
    return -1;
  if (!fs_enter())
    return -4;
  FSResult result;
  fs_result(&result, 1);
  int index = fs_root_free();
  if (index < 0) {
    fs_error(&result, FS_LOCAL, 0, 4);
    return fs_finish(&result, diagnostic, -7);
  }
  if (!fs_provider(&result))
    return fs_finish(&result, diagnostic, -10);
  FSRoot *root = &fs_roots[index];
  uint64_t generation = root->generation + 1;
  fs_zero(root, sizeof(*root));
  root->generation = generation;
  root->mode = FS_RESERVED;
  root->state = FS_ROOT;
  fs_copy(root->expected, expected, 40);
  WCHAR device[] = {decoded[0], L':', 0},
        anchor[] = {decoded[0], L':', L'\\', 0};
  int status = fs_mapping(root, device, 0, &result);
  if (status)
    goto fail;
  fs_os(&result, 5);
  if (GetDriveTypeW(anchor) != DRIVE_FIXED) {
    fs_error(&result, FS_LOCAL, 0, 6);
    status = -11;
    goto fail;
  }
  fs_os(&result, 1);
  HANDLE handle = CreateFileW(
      anchor, FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
      FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
  if (!handle || handle == INVALID_HANDLE_VALUE) {
    fs_error(&result, FS_WIN32, 1, GetLastError());
    status = -3;
    goto fail;
  }
  root->chain[0].value = handle;
  root->chain[0].ownership = FS_OWNED;
  root->count = 1;
  for (size_t i = 0; i < 1024; ++i)
    root->final_path[i] = (WCHAR)0xffff;
  fs_os(&result, 4);
  DWORD final_length =
      GetFinalPathNameByHandleW(handle, root->final_path, 1024, VOLUME_NAME_NT);
  if (!final_length || final_length >= 1024) {
    fs_error(&result, FS_WIN32, 4, GetLastError());
    status = -3;
    goto fail;
  }
  size_t target_length = 0;
  while (target_length < root->mapping_length && root->mapping[target_length])
    ++target_length;
  if (final_length != target_length + 1 ||
      root->final_path[final_length] != 0 ||
      root->final_path[target_length] != L'\\' ||
      !fs_same(root->final_path, root->mapping,
               target_length * sizeof(WCHAR))) {
    fs_error(&result, FS_LOCAL, 0, 6);
    status = -11;
    goto fail;
  }
  WCHAR filesystem[64];
  for (size_t i = 0; i < 64; ++i)
    filesystem[i] = (WCHAR)0xffff;
  fs_os(&result, 6);
  if (!GetVolumeInformationByHandleW(handle, NULL, 0, NULL, NULL, NULL,
                                     filesystem, 64)) {
    fs_error(&result, FS_WIN32, 6, GetLastError());
    status = -3;
    goto fail;
  }
  static const WCHAR ntfs[] = L"NTFS";
  if (!fs_same(filesystem, ntfs, sizeof(ntfs))) {
    fs_error(&result, FS_LOCAL, 0, 6);
    status = -11;
    goto fail;
  }
  status = fs_directory(handle, &root->chain[0].identity, &result);
  if (status)
    goto fail;
  if (root->chain[0].identity.VolumeSerialNumber != fs_be64(expected) ||
      !fs_same(&root->chain[0].identity.FileId, expected + 8, 16)) {
    fs_error(&result, FS_LOCAL, 0, 6);
    status = -11;
    goto fail;
  }
  status = fs_mapping(root, device, 1, &result);
  if (status)
    goto fail;
  for (size_t i = 0; i < components; ++i) {
    fs_prepare(&root->request, root->chain[root->count - 1].value,
               decoded + starts[i], lengths[i]);
    NTSTATUS raw = fs_create_request(&root->request, 1, FILE_OPEN, &result);
    if (raw == STATUS_PENDING) {
      root->mode = FS_RETIRED;
      root->state = FS_POISONED;
      root->flags |= FS_IN_FLIGHT | FS_RECONCILE | FS_QUARANTINE;
      fs_error(&result, FS_NT, 2, (uint32_t)raw);
      status = -3;
      goto retained;
    }
    if (raw != STATUS_SUCCESS) {
      fs_error(&result, FS_NT, 2, (uint32_t)raw);
      status = -3;
      if (root->request.handle != NULL) {
        root->mode = FS_RETIRED;
        root->state = FS_POISONED;
        root->flags |= FS_RECONCILE | FS_QUARANTINE;
        goto retained;
      }
      goto fail;
    }
    if (!root->request.handle || root->request.handle == INVALID_HANDLE_VALUE) {
      root->mode = FS_RETIRED;
      root->state = FS_POISONED;
      root->flags |= FS_RECONCILE | FS_QUARANTINE;
      fs_error(&result, FS_LOCAL, 2, 7);
      status = -3;
      goto retained;
    }
    FSHandle *next = &root->chain[root->count];
    next->value = root->request.handle;
    next->ownership = FS_OWNED;
    ++root->count;
    if (root->request.io.Status != STATUS_SUCCESS ||
        root->request.io.Information != FILE_OPENED) {
      fs_error(&result, FS_LOCAL, 2, 7);
      status = -3;
      goto fail;
    }
    status = fs_directory(next->value, &next->identity, &result);
    if (status)
      goto fail;
    if (next->identity.VolumeSerialNumber != fs_be64(expected)) {
      fs_error(&result, FS_LOCAL, 0, 6);
      status = -11;
      goto fail;
    }
  }
  if (!fs_same(&root->chain[root->count - 1].identity.FileId, expected + 24,
               16)) {
    fs_error(&result, FS_LOCAL, 0, 6);
    status = -11;
    goto fail;
  }
  root->mode = FS_PUBLIC;
  fs_result_root(&result, root);
  /* Diagnostic and token are bounded, disjoint, and prepared before exposure.
   */
  return fs_publish_token(&result, diagnostic, root_out,
                          (generation << 8) | (uint64_t)(index + 1));
fail:
  fs_root_cleanup(root, &result);
retained:
  fs_result_root(&result, root);
  return fs_finish(&result, diagnostic, status);
}

int32_t filesystem_upload_begin_exact(uint64_t root_token, const uint8_t *name,
                                      uint64_t name_length, uint64_t maximum,
                                      uint8_t *upload_out,
                                      uint64_t upload_length,
                                      uint8_t *diagnostic,
                                      uint64_t diagnostic_length) {
  FSView views[3];
  fs_view(views, name, name_length, 0);
  fs_view(views + 1, upload_out, upload_length, 1);
  fs_view(views + 2, diagnostic, diagnostic_length, 1);
  if (name_length != 73 || maximum > FS_MAXIMUM || upload_length != 8 ||
      diagnostic_length != 24 || !fs_shape(views, 3) ||
      !fs_name(name, name_length, 1))
    return -1;
  if (!fs_enter())
    return -4;
  FSResult result;
  fs_result(&result, 2);
  FSRoot *root = fs_root_token(root_token);
  if (!root)
    return fs_bad_token(&result, diagnostic);
  result.state = FS_ROOT;
  int index = fs_upload_free();
  if (index < 0) {
    fs_error(&result, FS_LOCAL, 0, 4);
    return fs_finish(&result, diagnostic, -7);
  }
  if (!fs_provider(&result))
    return fs_finish(&result, diagnostic, -10);
  FSUpload *upload = &fs_uploads[index];
  uint64_t generation = upload->generation + 1;
  fs_zero(upload, sizeof(*upload));
  upload->generation = generation;
  upload->mode = FS_RESERVED;
  upload->state = FS_WRITING;
  upload->maximum = maximum;
  upload->root_index = (uint8_t)(root - fs_roots);
  ++root->references;
  int status = fs_root_valid(root, &result);
  if (status)
    goto fail;
  WCHAR leaf[74];
  for (size_t i = 0; i < 73; ++i)
    leaf[i] = (WCHAR)name[i];
  leaf[73] = 0;
  fs_prepare(&upload->request, root->chain[root->count - 1].value, leaf, 73);
  NTSTATUS raw = fs_create_request(&upload->request, 0, FILE_CREATE, &result);
  if (raw == STATUS_PENDING) {
    upload->mode = FS_RETIRED;
    upload->state = FS_POISONED;
    upload->flags |= FS_IN_FLIGHT | FS_RECONCILE | FS_QUARANTINE;
    fs_error(&result, FS_NT, 2, (uint32_t)raw);
    status = -3;
    goto retained;
  }
  if (raw != STATUS_SUCCESS) {
    fs_error(&result, FS_NT, 2, (uint32_t)raw);
    status = raw == STATUS_OBJECT_NAME_COLLISION ? -5 : -3;
    if (upload->request.handle != NULL) {
      upload->file.ownership = FS_UNCONFIRMED;
      upload->mode = FS_RETIRED;
      upload->state = FS_POISONED;
      upload->flags |= FS_RECONCILE | FS_QUARANTINE;
      goto retained;
    }
    goto fail;
  }
  if (!upload->request.handle ||
      upload->request.handle == INVALID_HANDLE_VALUE) {
    upload->file.ownership = FS_UNCONFIRMED;
    upload->mode = FS_RETIRED;
    upload->state = FS_POISONED;
    upload->flags |= FS_RECONCILE | FS_QUARANTINE;
    fs_error(&result, FS_LOCAL, 2, 7);
    status = -3;
    goto retained;
  }
  upload->file.value = upload->request.handle;
  upload->file.ownership = FS_OWNED;
  upload->confirmed_new = upload->request.io.Status == STATUS_SUCCESS &&
                          upload->request.io.Information == FILE_CREATED;
  if (!upload->confirmed_new) {
    fs_error(&result, FS_LOCAL, 2, 7);
    status = -3;
    goto fail;
  }
  status = fs_file(upload, &upload->file.identity, &result, 0);
  if (status)
    goto fail;
  upload->mode = FS_PUBLIC;
  fs_result_upload(&result, upload);
  return fs_publish_token(&result, diagnostic, upload_out,
                          (generation << 8) | (uint64_t)(index + 5));
fail:
  fs_upload_cleanup(upload, &result);
retained:
  fs_result_upload(&result, upload);
  return fs_finish(&result, diagnostic, status);
}

static int32_t fs_upload_state_error(FSUpload *upload, FSResult *result,
                                     uint8_t *diagnostic) {
  fs_error(result, FS_LOCAL, 0, upload->flags & FS_DISPOSE_ATTEMPT ? 8 : 2);
  fs_result_upload(result, upload);
  return fs_finish(result, diagnostic, -6);
}
int32_t filesystem_upload_write_exact(uint64_t token, const uint8_t *input,
                                      uint64_t length, uint8_t *diagnostic,
                                      uint64_t diagnostic_length) {
  FSView views[2];
  fs_view(views, input, length, 0);
  fs_view(views + 1, diagnostic, diagnostic_length, 1);
  if (!length || length > 65536 || diagnostic_length != 24 ||
      !fs_shape(views, 2))
    return -1;
  if (!fs_enter())
    return -4;
  FSResult result;
  fs_result(&result, 3);
  FSUpload *upload = fs_upload_token(token);
  if (!upload)
    return fs_bad_token(&result, diagnostic);
  if (upload->state != FS_WRITING || (upload->flags & FS_DISPOSE_ATTEMPT))
    return fs_upload_state_error(upload, &result, diagnostic);
  if (length > upload->maximum - upload->total) {
    fs_error(&result, FS_LOCAL, 0, 3);
    fs_result_upload(&result, upload);
    return fs_finish(&result, diagnostic, -6);
  }
  uint64_t cursor = 0;
  int status = 0;
  for (size_t attempt = 0; attempt < 8 && cursor < length; ++attempt) {
    DWORD written = 0, remaining = (DWORD)(length - cursor);
    fs_os(&result, 8);
    BOOL good;
#if defined(JADREN_FILESYSTEM_TESTS)
    if (fs_fault(8, 1)) {
      SetLastError(ERROR_WRITE_FAULT);
      good = FALSE;
    } else if (fs_fault(8, 4)) {
      written = 0;
      good = TRUE;
    } else if (fs_fault(8, 5)) {
      written = remaining + 1;
      good = TRUE;
    } else if (fs_fault(8, 3))
      good = WriteFile(upload->file.value, input + cursor, 1, &written, NULL);
    else
#endif
      good = WriteFile(upload->file.value, input + cursor, remaining, &written,
                       NULL);
    if (!good) {
      fs_error(&result, FS_WIN32, 8, GetLastError());
      status = -3;
      break;
    }
    if (!written || written > remaining) {
      fs_error(&result, FS_LOCAL, 8, 7);
      status = -3;
      break;
    }
    upload->total += written;
    cursor += written;
  }
  if (cursor != length && !status) {
    fs_error(&result, FS_LOCAL, 8, 7);
    status = -3;
  }
  if (status)
    upload->state = FS_POISONED;
  fs_result_upload(&result, upload);
  return fs_finish(&result, diagnostic, status);
}
int32_t filesystem_upload_seal(uint64_t token, uint64_t expected_length,
                               uint8_t *diagnostic,
                               uint64_t diagnostic_length) {
  FSView view;
  fs_view(&view, diagnostic, diagnostic_length, 1);
  if (diagnostic_length != 24 || !fs_shape(&view, 1))
    return -1;
  if (!fs_enter())
    return -4;
  FSResult result;
  fs_result(&result, 4);
  FSUpload *upload = fs_upload_token(token);
  if (!upload)
    return fs_bad_token(&result, diagnostic);
  if (upload->state != FS_WRITING || (upload->flags & FS_DISPOSE_ATTEMPT))
    return fs_upload_state_error(upload, &result, diagnostic);
  if (expected_length != upload->total || expected_length > upload->maximum) {
    fs_error(&result, FS_LOCAL, 0, 3);
    fs_result_upload(&result, upload);
    return fs_finish(&result, diagnostic, -6);
  }
  FILE_ID_INFO identity;
  int status = fs_root_valid(&fs_roots[upload->root_index], &result);
  if (!status)
    status = fs_file(upload, &identity, &result, upload->total);
  if (!status && !fs_identity_equal(&identity, &upload->file.identity)) {
    fs_error(&result, FS_LOCAL, 0, 6);
    status = -11;
  }
  if (!status) {
    fs_os(&result, 9);
    BOOL flushed;
#if defined(JADREN_FILESYSTEM_TESTS)
    if (fs_fault(9, 1)) {
      SetLastError(ERROR_WRITE_FAULT);
      flushed = FALSE;
    } else
#endif
      flushed = FlushFileBuffers(upload->file.value);
    if (!flushed) {
      fs_error(&result, FS_WIN32, 9, GetLastError());
      status = -3;
    }
  }
  upload->state = status ? FS_POISONED : FS_SEALED;
  fs_result_upload(&result, upload);
  return fs_finish(&result, diagnostic, status);
}
int32_t filesystem_upload_publish_exact(uint64_t token, const uint8_t *name,
                                        uint64_t name_length,
                                        uint8_t *diagnostic,
                                        uint64_t diagnostic_length) {
  FSView views[2];
  fs_view(views, name, name_length, 0);
  fs_view(views + 1, diagnostic, diagnostic_length, 1);
  if (name_length != 72 || diagnostic_length != 24 || !fs_shape(views, 2) ||
      !fs_name(name, name_length, 0))
    return -1;
  if (!fs_enter())
    return -4;
  FSResult result;
  fs_result(&result, 5);
  FSUpload *upload = fs_upload_token(token);
  if (!upload)
    return fs_bad_token(&result, diagnostic);
  if (upload->state != FS_SEALED || upload->publication_attempted ||
      (upload->flags & FS_DISPOSE_ATTEMPT))
    return fs_upload_state_error(upload, &result, diagnostic);
  FILE_ID_INFO identity;
  int status = fs_root_valid(&fs_roots[upload->root_index], &result);
  if (!status)
    status = fs_file(upload, &identity, &result, upload->total);
  if (!status && !fs_identity_equal(&identity, &upload->file.identity)) {
    fs_error(&result, FS_LOCAL, 0, 6);
    status = -11;
  }
  if (status) {
    upload->state = FS_POISONED;
    fs_result_upload(&result, upload);
    return fs_finish(&result, diagnostic, status);
  }
  fs_zero(&upload->rename, sizeof(upload->rename));
  fs_zero(&upload->rename_io, sizeof(upload->rename_io));
  FILE_RENAME_INFO *wire = (FILE_RENAME_INFO *)&upload->rename;
  wire->ReplaceIfExists = FALSE;
  wire->RootDirectory = fs_roots[upload->root_index]
                            .chain[fs_roots[upload->root_index].count - 1]
                            .value;
  wire->FileNameLength = 144;
  WCHAR leaf[73];
  for (size_t i = 0; i < 72; ++i)
    leaf[i] = (WCHAR)name[i];
  leaf[72] = 0;
  fs_copy(upload->rename.bytes + offsetof(FILE_RENAME_INFO, FileName), leaf,
          sizeof(leaf));
  upload->publication_attempted = 1;
  fs_os(&result, 10);
  NTSTATUS raw = fs_fault(10, 2)
                     ? STATUS_PENDING
                     : fs_nt_set(upload->file.value, &upload->rename_io, wire,
                                 168, (FILE_INFORMATION_CLASS)10);
  if (raw == STATUS_PENDING) {
    upload->mode = FS_RETIRED;
    upload->flags |= FS_IN_FLIGHT | FS_RECONCILE | FS_QUARANTINE;
  }
  if (raw != STATUS_SUCCESS) {
    upload->state = FS_PUBLICATION_UNKNOWN;
    upload->flags |= FS_RECONCILE;
    fs_error(&result, FS_NT, 10, (uint32_t)raw);
    status = -8;
  } else {
    upload->state = FS_PUBLISHED;
    upload->flags |= FS_RENAME_CONFIRMED;
  }
  fs_result_upload(&result, upload);
  return fs_finish(&result, diagnostic, status);
}
int32_t filesystem_upload_abort(uint64_t token, uint8_t *diagnostic,
                                uint64_t diagnostic_length) {
  FSView view;
  fs_view(&view, diagnostic, diagnostic_length, 1);
  if (diagnostic_length != 24 || !fs_shape(&view, 1))
    return -1;
  if (!fs_enter())
    return -4;
  FSResult result;
  fs_result(&result, 6);
  FSUpload *upload = fs_upload_token(token);
  if (!upload)
    return fs_bad_token(&result, diagnostic);
  if ((upload->state != FS_WRITING && upload->state != FS_SEALED &&
       upload->state != FS_POISONED) ||
      upload->publication_attempted || (upload->flags & FS_DISPOSE_ATTEMPT))
    return fs_upload_state_error(upload, &result, diagnostic);
  upload->flags |= FS_DISPOSE_ATTEMPT;
  if (!fs_dispose(upload->file.value, &result)) {
    fs_error(&result, FS_WIN32, 11, GetLastError());
    upload->state = FS_POISONED;
    upload->flags |= FS_CLEANUP_FAILED | FS_RECONCILE;
    fs_result_upload(&result, upload);
    return fs_finish(&result, diagnostic, -3);
  }
  upload->disposal_confirmed = 1;
  if (!fs_close(upload->file.value, &result)) {
    fs_error(&result, FS_WIN32, 12, GetLastError());
    upload->file.ownership = FS_CLOSE_UNKNOWN;
    upload->state = FS_RELEASE_UNKNOWN;
    upload->mode = FS_RETIRED;
    upload->flags |= FS_CLEANUP_FAILED | FS_RECONCILE | FS_QUARANTINE;
    fs_result_upload(&result, upload);
    return fs_finish(&result, diagnostic, -9);
  }
  upload->file.ownership = FS_CLOSED;
  upload->state = FS_ABORTED;
  upload->mode = FS_FREE;
  --fs_roots[upload->root_index].references;
  fs_result_upload(&result, upload);
  return fs_finish(&result, diagnostic, 0);
}
int32_t filesystem_upload_close(uint64_t token, uint8_t *diagnostic,
                                uint64_t diagnostic_length) {
  FSView view;
  fs_view(&view, diagnostic, diagnostic_length, 1);
  if (diagnostic_length != 24 || !fs_shape(&view, 1))
    return -1;
  if (!fs_enter())
    return -4;
  FSResult result;
  fs_result(&result, 7);
  FSUpload *upload = fs_upload_token(token);
  if (!upload)
    return fs_bad_token(&result, diagnostic);
  if (upload->state != FS_PUBLISHED && upload->state != FS_PUBLICATION_UNKNOWN)
    return fs_upload_state_error(upload, &result, diagnostic);
  if (!fs_close(upload->file.value, &result)) {
    fs_error(&result, FS_WIN32, 12, GetLastError());
    upload->file.ownership = FS_CLOSE_UNKNOWN;
    upload->state = FS_RELEASE_UNKNOWN;
    upload->mode = FS_RETIRED;
    upload->flags |= FS_CLEANUP_FAILED | FS_RECONCILE | FS_QUARANTINE;
    fs_result_upload(&result, upload);
    return fs_finish(&result, diagnostic, -9);
  }
  upload->file.ownership = FS_CLOSED;
  upload->state = FS_RELEASED;
  upload->mode = FS_FREE;
  --fs_roots[upload->root_index].references;
  fs_result_upload(&result, upload);
  return fs_finish(&result, diagnostic, 0);
}
int32_t filesystem_root_close(uint64_t token, uint8_t *diagnostic,
                              uint64_t diagnostic_length) {
  FSView view;
  fs_view(&view, diagnostic, diagnostic_length, 1);
  if (diagnostic_length != 24 || !fs_shape(&view, 1))
    return -1;
  if (!fs_enter())
    return -4;
  FSResult result;
  fs_result(&result, 8);
  FSRoot *root = fs_root_token(token);
  if (!root)
    return fs_bad_token(&result, diagnostic);
  if (root->references) {
    fs_error(&result, FS_LOCAL, 0, 2);
    fs_result_root(&result, root);
    return fs_finish(&result, diagnostic, -6);
  }
  fs_root_cleanup(root, &result);
  fs_result_root(&result, root);
  if (root->mode != FS_FREE) {
    fs_error(&result, FS_WIN32, 12, result.cleanup_code);
    result.cleanup_domain = 0;
    result.cleanup_operation = 0;
    result.cleanup_code = 0;
    return fs_finish(&result, diagnostic, -9);
  }
  return fs_finish(&result, diagnostic, 0);
}

static int32_t fs_reader_state_error(FSReader *reader, FSResult *result,
                                     uint8_t *diagnostic) {
  fs_error(result, FS_LOCAL, 0, 2);
  fs_result_reader(result, reader);
  return fs_finish(result, diagnostic, -6);
}

int32_t filesystem_read_open_exact(uint64_t root_token, const uint8_t *path,
                                   uint64_t path_length, uint8_t *reader_out,
                                   uint64_t reader_length, uint8_t *size_out,
                                   uint64_t size_length, uint8_t *diagnostic,
                                   uint64_t diagnostic_length) {
  FSView views[4];
  fs_view(views, path, path_length, 0);
  fs_view(views + 1, reader_out, reader_length, 1);
  fs_view(views + 2, size_out, size_length, 1);
  fs_view(views + 3, diagnostic, diagnostic_length, 1);
  WCHAR decoded[512];
  size_t units = 0;
  uint16_t starts[16], lengths[16];
  uint8_t components = 0;
  if (!path_length || path_length > 2048 || reader_length != 8 ||
      size_length != 8 || diagnostic_length != 24 || !fs_shape(views, 4) ||
      !fs_decode(path, path_length, decoded, &units) ||
      !fs_relative_grammar(decoded, units, starts, lengths, &components))
    return -1;
  if (!fs_enter())
    return -4;
  FSResult result;
  fs_result(&result, 9);
  FSRoot *root = fs_root_token(root_token);
  if (!root)
    return fs_bad_token(&result, diagnostic);
  result.state = FS_ROOT;
  int index = fs_reader_free();
  if (index < 0) {
    fs_error(&result, FS_LOCAL, 0, 4);
    return fs_finish(&result, diagnostic, -7);
  }
  if (!fs_provider(&result))
    return fs_finish(&result, diagnostic, -10);
  FSReader *reader = &fs_readers[index];
  uint64_t generation = reader->generation + 1;
  fs_zero(reader, sizeof(*reader));
  reader->generation = generation;
  reader->mode = FS_RESERVED;
  reader->state = FS_READING;
  reader->root_index = (uint8_t)(root - fs_roots);
  ++root->references;
  int status = fs_root_valid(root, &result);
  if (status)
    goto fail;
  for (size_t component = 0; component < components; ++component) {
    int directory = component + 1 < components;
    HANDLE parent = reader->count ? reader->directories[reader->count - 1].value
                                  : root->chain[root->count - 1].value;
    fs_prepare(&reader->request, parent, decoded + starts[component],
               lengths[component]);
    NTSTATUS raw = fs_read_create_request(&reader->request, directory, &result);
    if (raw == STATUS_PENDING) {
      reader->mode = FS_RETIRED;
      reader->state = FS_POISONED;
      reader->flags |= FS_IN_FLIGHT | FS_RECONCILE | FS_QUARANTINE;
      fs_error(&result, FS_NT, 2, (uint32_t)raw);
      status = -3;
      goto retained;
    }
    if (raw != STATUS_SUCCESS) {
      fs_error(&result, FS_NT, 2, (uint32_t)raw);
      status = -3;
      if (reader->request.handle != NULL) {
        reader->mode = FS_RETIRED;
        reader->state = FS_POISONED;
        reader->flags |= FS_RECONCILE | FS_QUARANTINE;
        goto retained;
      }
      goto fail;
    }
    HANDLE opened = reader->request.handle;
    if (!opened || opened == INVALID_HANDLE_VALUE) {
      reader->mode = FS_RETIRED;
      reader->state = FS_POISONED;
      reader->flags |= FS_RECONCILE | FS_QUARANTINE;
      fs_error(&result, FS_LOCAL, 2, 7);
      status = -3;
      goto retained;
    }
    reader->request.handle = NULL;
    if (directory) {
      if (reader->count >= 15) {
        fs_error(&result, FS_LOCAL, 2, 7);
        status = -11;
        goto fail;
      }
      FSHandle *next = &reader->directories[reader->count];
      next->value = opened;
      next->ownership = FS_OWNED;
      ++reader->count;
      if (reader->request.io.Status != STATUS_SUCCESS ||
          reader->request.io.Information != FILE_OPENED) {
        fs_error(&result, FS_LOCAL, 2, 7);
        status = -3;
        goto fail;
      }
      status = fs_directory(opened, &next->identity, &result);
      if (status)
        goto fail;
      if (next->identity.VolumeSerialNumber != fs_be64(root->expected)) {
        fs_error(&result, FS_LOCAL, 0, 6);
        status = -11;
        goto fail;
      }
    } else {
      reader->file.value = opened;
      reader->file.ownership = FS_OWNED;
      if (reader->request.io.Status != STATUS_SUCCESS ||
          reader->request.io.Information != FILE_OPENED) {
        fs_error(&result, FS_LOCAL, 2, 7);
        status = -3;
        goto fail;
      }
      status = fs_read_file_info(opened, root, &reader->file.identity,
                                 &reader->size, &result);
      if (status)
        goto fail;
    }
  }
  reader->mode = FS_PUBLIC;
  fs_result_reader(&result, reader);
  fs_diagnostic(&result, diagnostic);
  fs_put64(reader_out, (generation << 8) | (uint64_t)(index + 13));
  fs_put64(size_out, reader->size);
  atomic_store_explicit(&fs_guard, 0, memory_order_release);
  return 0;
fail:
  fs_reader_cleanup(reader, &result);
retained:
  fs_result_reader(&result, reader);
  return fs_finish(&result, diagnostic, status);
}

int32_t filesystem_read_at_exact(uint64_t token, uint64_t offset,
                                 uint8_t *output, uint64_t output_length,
                                 uint8_t *count_out, uint64_t count_length,
                                 uint8_t *diagnostic,
                                 uint64_t diagnostic_length) {
  FSView views[3];
  fs_view(views, output, output_length, 1);
  fs_view(views + 1, count_out, count_length, 1);
  fs_view(views + 2, diagnostic, diagnostic_length, 1);
  if (!output_length || output_length > 65536 || count_length != 8 ||
      diagnostic_length != 24 || !fs_shape(views, 3))
    return -1;
  if (!fs_enter())
    return -4;
  FSResult result;
  fs_result(&result, 10);
  FSReader *reader = fs_reader_token(token);
  if (!reader)
    return fs_bad_token(&result, diagnostic);
  if (reader->state != FS_READING || reader->file.ownership != FS_OWNED)
    return fs_reader_state_error(reader, &result, diagnostic);
  FSRoot *root = &fs_roots[reader->root_index];
  int status = fs_reader_valid(reader, root, &result);
  if (status) {
    fs_result_reader(&result, reader);
    return fs_finish(&result, diagnostic, status);
  }
  if (offset > reader->size) {
    fs_error(&result, FS_LOCAL, 0, 3);
    fs_result_reader(&result, reader);
    return fs_finish(&result, diagnostic, -6);
  }
  uint64_t amount = reader->size - offset;
  if (amount > output_length)
    amount = output_length;
  fs_zero(reader->staging, sizeof(reader->staging));
  if (amount) {
    LARGE_INTEGER distance, observed;
    distance.QuadPart = (LONGLONG)offset;
    observed.QuadPart = -1;
    fs_os(&result, 17);
    BOOL positioned;
#if defined(JADREN_FILESYSTEM_TESTS)
    if (fs_fault(17, 1)) {
      SetLastError(ERROR_SEEK);
      positioned = FALSE;
    } else
#endif
      positioned =
          SetFilePointerEx(reader->file.value, distance, &observed, FILE_BEGIN);
    if (!positioned) {
      fs_error(&result, FS_WIN32, 17, GetLastError());
      status = -3;
      goto read_fail;
    }
    if (observed.QuadPart != distance.QuadPart) {
      fs_error(&result, FS_LOCAL, 17, 7);
      status = -3;
      goto read_fail;
    }
    uint64_t cursor = 0;
    for (size_t attempt = 0; attempt < 8 && cursor < amount; ++attempt) {
      DWORD received = 0, remaining = (DWORD)(amount - cursor);
      fs_os(&result, 18);
      BOOL good;
#if defined(JADREN_FILESYSTEM_TESTS)
      if (fs_fault(18, 1)) {
        SetLastError(ERROR_READ_FAULT);
        good = FALSE;
      } else if (fs_fault(18, 4)) {
        received = 0;
        good = TRUE;
      } else if (fs_fault(18, 5)) {
        received = remaining + 1;
        good = TRUE;
      } else if (fs_fault(18, 3))
        good = ReadFile(reader->file.value, reader->staging + cursor, 1,
                        &received, NULL);
      else
#endif
        good = ReadFile(reader->file.value, reader->staging + cursor, remaining,
                        &received, NULL);
      if (!good) {
        fs_error(&result, FS_WIN32, 18, GetLastError());
        status = -3;
        break;
      }
      if (!received || received > remaining) {
        fs_error(&result, FS_LOCAL, 18, 7);
        status = -3;
        break;
      }
      cursor += received;
    }
    if (!status && cursor != amount) {
      fs_error(&result, FS_LOCAL, 18, 7);
      status = -3;
    }
    if (status)
      goto read_fail;
  }
  fs_copy(output, reader->staging, (size_t)amount);
  fs_put64(count_out, amount);
  fs_zero(reader->staging, sizeof(reader->staging));
  fs_result_reader(&result, reader);
  return fs_finish(&result, diagnostic, 0);
read_fail:
  fs_zero(reader->staging, sizeof(reader->staging));
  fs_result_reader(&result, reader);
  return fs_finish(&result, diagnostic, status);
}

int32_t filesystem_read_close(uint64_t token, uint8_t *diagnostic,
                              uint64_t diagnostic_length) {
  FSView view;
  fs_view(&view, diagnostic, diagnostic_length, 1);
  if (diagnostic_length != 24 || !fs_shape(&view, 1))
    return -1;
  if (!fs_enter())
    return -4;
  FSResult result;
  fs_result(&result, 11);
  FSReader *reader = fs_reader_token(token);
  if (!reader)
    return fs_bad_token(&result, diagnostic);
  if (reader->state != FS_READING)
    return fs_reader_state_error(reader, &result, diagnostic);
  fs_reader_cleanup(reader, &result);
  fs_result_reader(&result, reader);
  if (reader->mode != FS_FREE) {
    fs_error(&result, FS_WIN32, 12, result.cleanup_code);
    return fs_finish(&result, diagnostic, -9);
  }
  return fs_finish(&result, diagnostic, 0);
}

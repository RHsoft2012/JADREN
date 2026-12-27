/* Private Windows password/hash boundary. See the accepted
 * JADREN_SERVER_PASSWORD_IMPLEMENTATION_DECISION. This adapter is deliberately
 * separate from frozen crypto_runtime.c. Caller-owned borrowed storage must
 * remain live for the synchronous call; raw integer shape checks do not prove
 * mapped memory. No credentials, logging, fallback or cached handles live here.
 * Compile-time test defines affect isolated probes only, never release inputs.
 */
#include <stddef.h>
#include <stdint.h>

_Static_assert(sizeof(void *) == 8, "password requires 64-bit pointers");
_Static_assert(sizeof(size_t) == 8, "password requires 64-bit size_t");
_Static_assert(sizeof(uint64_t) == 8, "password requires 64-bit lengths");
_Static_assert(sizeof(int32_t) == 4, "password requires 32-bit statuses");

#if defined(_WIN32) && !defined(JADREN_PASSWORD_TEST_UNSUPPORTED)
#define JADREN_PASSWORD_WINDOWS 1
#endif

/* Volatile byte stores must survive optimized code generation. This guarantees
 * clearing on returned paths, not process crash, asynchronous cancellation,
 * provider internals or historical copies in registers/stack/caller inputs.
 */
static void password_wipe(uint8_t *data, uint64_t length) {
  volatile uint8_t *bytes = data;
  uint64_t index;
  for (index = 0; index < length; ++index) {
    bytes[index] = 0;
  }
}

static int password_range(const uint8_t *data, uint64_t length) {
  if (length == 0) {
    return 1;
  }
  if (data == NULL) {
    return 0;
  }
  return (uintptr_t)data <= UINTPTR_MAX - (uintptr_t)(length - 1);
}

/* Both inclusive ranges are checked before this helper. Integer comparisons
 * avoid C pointer ordering/subtraction between unrelated live allocations.
 * Empty read views cannot overlap; read/read overlap is otherwise permitted.
 */
static int password_overlaps(const uint8_t *input, uint64_t length,
                             const uint8_t *output) {
  uintptr_t first;
  uintptr_t last;
  uintptr_t output_first;
  uintptr_t output_last;
  if (length == 0) {
    return 0;
  }
  first = (uintptr_t)input;
  last = first + (uintptr_t)(length - 1);
  output_first = (uintptr_t)output;
  output_last = output_first + 31;
  return first <= output_last && output_first <= last;
}

static int password_output_shape(uint8_t *output, uint64_t length) {
  return length == 32 && password_range(output, length);
}

#if defined(JADREN_PASSWORD_WINDOWS)
/* Exact SDK-compatible freestanding declarations. Production objects do not
 * include the SDK, CRT or bcrypt import library. SDK parity is a blocking gate.
 */
typedef unsigned int JadrenPasswordUint;
typedef unsigned long JadrenPasswordDword;
typedef unsigned long JadrenPasswordUlong;
typedef unsigned long long JadrenPasswordUlonglong;
typedef long JadrenPasswordNtstatus;
typedef int JadrenPasswordBool;
typedef wchar_t JadrenPasswordWchar;
/* SDK STRICT HMODULE uses this opaque tag. Keeping its exact C type enables
 * full function-type parity as well as the reviewed64-bit representation. */
struct HINSTANCE__;
typedef struct HINSTANCE__ *JadrenPasswordModule;
typedef intptr_t(__stdcall *JadrenPasswordFarproc)(void);
typedef JadrenPasswordNtstatus(__stdcall *JadrenPasswordOpenFn)(
    void **, const JadrenPasswordWchar *, const JadrenPasswordWchar *,
    JadrenPasswordUlong);
typedef JadrenPasswordNtstatus(__stdcall *JadrenPasswordCloseFn)(
    void *, JadrenPasswordUlong);
typedef JadrenPasswordNtstatus(__stdcall *JadrenPasswordHashFn)(
    void *, uint8_t *, JadrenPasswordUlong, uint8_t *, JadrenPasswordUlong,
    uint8_t *, JadrenPasswordUlong);
typedef JadrenPasswordNtstatus(__stdcall *JadrenPasswordDeriveFn)(
    void *, uint8_t *, JadrenPasswordUlong, uint8_t *, JadrenPasswordUlong,
    JadrenPasswordUlonglong, uint8_t *, JadrenPasswordUlong,
    JadrenPasswordUlong);
_Static_assert(sizeof(JadrenPasswordWchar) == 2, "Windows UTF16 width");
_Static_assert(sizeof(JadrenPasswordDword) == 4, "Windows DWORD width");
_Static_assert(sizeof(JadrenPasswordUlong) == 4, "CNG ULONG width");
_Static_assert(sizeof(JadrenPasswordUlonglong) == 8, "CNG iteration width");
_Static_assert(sizeof(JadrenPasswordNtstatus) == 4, "CNG NTSTATUS width");
_Static_assert(sizeof(JadrenPasswordBool) == 4, "Windows BOOL width");
_Static_assert(sizeof(JadrenPasswordHashFn) == 8,
               "Windows function pointer width");

#if defined(JADREN_PASSWORD_TEST_WINDOWS)
#define PASSWORD_OS(name) jadren_password_test_##name
#define PASSWORD_IMPORT
#else
#define PASSWORD_OS(name) name
#define PASSWORD_IMPORT __declspec(dllimport)
#endif
PASSWORD_IMPORT JadrenPasswordUint __stdcall
PASSWORD_OS(GetSystemDirectoryW)(JadrenPasswordWchar *, JadrenPasswordUint);
PASSWORD_IMPORT JadrenPasswordModule __stdcall
PASSWORD_OS(LoadLibraryExW)(const JadrenPasswordWchar *, void *,
                            JadrenPasswordDword);
PASSWORD_IMPORT JadrenPasswordDword __stdcall
PASSWORD_OS(GetModuleFileNameW)(JadrenPasswordModule, JadrenPasswordWchar *,
                                JadrenPasswordDword);
PASSWORD_IMPORT JadrenPasswordFarproc __stdcall
PASSWORD_OS(GetProcAddress)(JadrenPasswordModule, const char *);
PASSWORD_IMPORT JadrenPasswordBool __stdcall
PASSWORD_OS(FreeLibrary)(JadrenPasswordModule);

static JadrenPasswordWchar password_ascii_fold(JadrenPasswordWchar value) {
  if (value >= (JadrenPasswordWchar)'A' && value <= (JadrenPasswordWchar)'Z') {
    return (JadrenPasswordWchar)(value + ('a' - 'A'));
  }
  return value;
}

/* Held module reference, absolute System32 path and checked provenance. CLI
 * host policy excludes DllMain/loader lock, .local/SxS and injected modules;
 * post-load rejection cannot undo foreign DllMain execution. No search
 * fallback.
 */
static JadrenPasswordModule password_load(void) {
  JadrenPasswordWchar requested[512];
  JadrenPasswordWchar observed[512];
  static const JadrenPasswordWchar suffix[] = L"bcrypt.dll";
  JadrenPasswordUint directory_length;
  JadrenPasswordDword observed_length;
  uint32_t index;
  uint32_t path_length;
  JadrenPasswordModule module;
  for (index = 0; index < 512; ++index) {
    requested[index] = (JadrenPasswordWchar)0xffff;
    observed[index] = (JadrenPasswordWchar)0xffff;
  }
  directory_length = PASSWORD_OS(GetSystemDirectoryW)(requested, 512);
  if (directory_length == 0 || directory_length >= 512 ||
      requested[directory_length] != 0) {
    return NULL;
  }
  if (!((directory_length >= 3 && requested[1] == ':' && requested[2] == '\\' &&
         ((requested[0] >= 'A' && requested[0] <= 'Z') ||
          (requested[0] >= 'a' && requested[0] <= 'z'))) ||
        (directory_length >= 5 && requested[0] == '\\' &&
         requested[1] == '\\'))) {
    return NULL;
  }
  for (index = 0; index < directory_length; ++index) {
    if (requested[index] == 0) {
      return NULL;
    }
  }
  path_length = directory_length;
  if (requested[path_length - 1] != '\\') {
    if (path_length + 1 >= 512) {
      return NULL;
    }
    requested[path_length++] = '\\';
  }
  if (path_length + 11 > 512) {
    return NULL;
  }
  for (index = 0; index < 11; ++index) {
    requested[path_length + index] = suffix[index];
  }
  path_length += 10;
  module = PASSWORD_OS(LoadLibraryExW)(requested, NULL, 0x00000800UL);
  if (module == NULL) {
    return NULL;
  }
  observed_length = PASSWORD_OS(GetModuleFileNameW)(module, observed, 512);
  if (observed_length != 0 && observed_length < 512 &&
      observed_length == path_length && observed[observed_length] == 0) {
    for (index = 0; index < path_length; ++index) {
      if (password_ascii_fold(requested[index]) !=
          password_ascii_fold(observed[index])) {
        break;
      }
    }
    if (index == path_length) {
      return module;
    }
  }
  /* Exactly one release after each successful load, even failed provenance.
   * OS unload failure cannot be repaired or guarantee resource reclamation.
   */
  (void)PASSWORD_OS(FreeLibrary)(module);
  return NULL;
}

/* All caller views passed here were fully validated before any OS call/write.
 * The provider's SDK non-const input types do not permit modifying input;
 * casts preserve the externally reviewed read-only ownership contract.
 */
static int32_t password_windows(uint32_t operation, const uint8_t *key,
                                uint64_t key_length, const uint8_t *input,
                                uint64_t input_length, uint8_t *output) {
  static const JadrenPasswordWchar algorithm[] = L"SHA256";
  static const JadrenPasswordWchar implementation[] =
      L"Microsoft Primitive Provider";
  static const uint8_t empty_input = 0;
  uint8_t digest[32];
  JadrenPasswordModule module;
  void *handle = NULL;
  JadrenPasswordOpenFn open_provider = NULL;
  JadrenPasswordCloseFn close_provider = NULL;
  JadrenPasswordHashFn hash = NULL;
  JadrenPasswordDeriveFn derive = NULL;
  uint32_t index;
  int32_t status = -2;
  password_wipe(digest, 32);
  module = password_load();
  if (module != NULL) {
    /* Resolve cleanup and operation before acquisition: no missing symbol
     * can leave a successfully acquired handle without its close function.
     */
    open_provider = (JadrenPasswordOpenFn)PASSWORD_OS(GetProcAddress)(
        module, "BCryptOpenAlgorithmProvider");
    close_provider = (JadrenPasswordCloseFn)PASSWORD_OS(GetProcAddress)(
        module, "BCryptCloseAlgorithmProvider");
    if (operation == 2) {
      derive = (JadrenPasswordDeriveFn)PASSWORD_OS(GetProcAddress)(
          module, "BCryptDeriveKeyPBKDF2");
    } else {
      hash = (JadrenPasswordHashFn)PASSWORD_OS(GetProcAddress)(module,
                                                               "BCryptHash");
    }
    if (open_provider != NULL && close_provider != NULL &&
        (hash != NULL || derive != NULL)) {
      JadrenPasswordNtstatus opened =
          open_provider(&handle, algorithm, implementation,
                        operation == 0 ? 0UL : 0x00000008UL);
      /* Failed status makes even a nonNULL output handle untrusted. Only
       * STATUS_SUCCESS + nonNULL grants ownership, use and one close.
       */
      if (opened == 0 && handle != NULL) {
        if (operation == 2) {
          if (derive(handle, (uint8_t *)key, (JadrenPasswordUlong)key_length,
                     (uint8_t *)input, (JadrenPasswordUlong)input_length,
                     600000ULL, digest, 32UL, 0UL) == 0) {
            status = 0;
          }
        } else {
          const uint8_t *data = input_length == 0 ? &empty_input : input;
          if (hash(handle, (uint8_t *)key, (JadrenPasswordUlong)key_length,
                   (uint8_t *)data, (JadrenPasswordUlong)input_length, digest,
                   32UL) == 0) {
            status = 0;
          }
        }
        if (close_provider(handle, 0UL) != 0) {
          status = -2;
        }
      }
    }
    if (PASSWORD_OS(FreeLibrary)(module) == 0) {
      status = -2;
    }
  }
  /* Publish only after the entire operation and both cleanup calls succeeded.
   * Errors wipe every valid caller-output byte, including its prior contents.
   */
  if (status == 0) {
    for (index = 0; index < 32; ++index) {
      output[index] = digest[index];
    }
  } else {
    password_wipe(output, 32);
  }
  password_wipe(digest, 32);
  return status;
}
#endif

int32_t crypto_sha256_exact(const uint8_t *input, uint64_t input_length,
                            uint8_t *output, uint64_t output_length) {
  if (input_length > 65536 || !password_range(input, input_length) ||
      !password_output_shape(output, output_length)) {
    return -1;
  }
  if (password_overlaps(input, input_length, output)) {
    return -1;
  }
#if defined(JADREN_PASSWORD_WINDOWS)
  return password_windows(0, NULL, 0, input, input_length, output);
#else
  password_wipe(output, 32);
  return -3;
#endif
}

int32_t crypto_hmac_sha256_exact(const uint8_t *key, uint64_t key_length,
                                 const uint8_t *input, uint64_t input_length,
                                 uint8_t *output, uint64_t output_length) {
  if (key_length == 0 || key_length > 1024 || input_length > 65536 ||
      !password_range(key, key_length) ||
      !password_range(input, input_length) ||
      !password_output_shape(output, output_length)) {
    return -1;
  }
  if (password_overlaps(key, key_length, output) ||
      password_overlaps(input, input_length, output)) {
    return -1;
  }
#if defined(JADREN_PASSWORD_WINDOWS)
  return password_windows(1, key, key_length, input, input_length, output);
#else
  password_wipe(output, 32);
  return -3;
#endif
}

int32_t crypto_password_pbkdf2_sha256_v1_exact(
    const uint8_t *password, uint64_t password_length, const uint8_t *salt,
    uint64_t salt_length, uint8_t *output, uint64_t output_length) {
  if (password_length == 0 || password_length > 1024 || salt_length != 32 ||
      !password_range(password, password_length) ||
      !password_range(salt, salt_length) ||
      !password_output_shape(output, output_length)) {
    return -1;
  }
  if (password_overlaps(password, password_length, output) ||
      password_overlaps(salt, salt_length, output)) {
    return -1;
  }
#if defined(JADREN_PASSWORD_WINDOWS)
  return password_windows(2, password, password_length, salt, salt_length,
                          output);
#else
  password_wipe(output, 32);
  return -3;
#endif
}

int32_t crypto_equal_32_exact(const uint8_t *left, uint64_t left_length,
                              const uint8_t *right, uint64_t right_length) {
  const volatile uint8_t *left_bytes;
  const volatile uint8_t *right_bytes;
  uint32_t difference = 0;
  uint32_t index;
  if (left_length != 32 || right_length != 32 ||
      !password_range(left, left_length) ||
      !password_range(right, right_length)) {
    return -1;
  }
  left_bytes = left;
  right_bytes = right;
  /* Every pair is read before deciding. The matching O0/O2 assembly gate must
   * inspect content-independent control flow; no universal timing claim.
   */
  for (index = 0; index < 32; ++index) {
    difference |= (uint32_t)(left_bytes[index] ^ right_bytes[index]);
  }
  return difference == 0 ? 0 : 1;
}

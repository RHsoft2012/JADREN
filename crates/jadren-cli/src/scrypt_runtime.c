/* Fixed Dotaznik scrypt profile. OpenSSL is loaded only from the explicit
 * JADREN_SCRYPT_OPENSSL_DLL administrator setting; no PATH lookup or static
 * OpenSSL import is used. Caller-owned views must stay live for this call.
 */
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

_Static_assert(sizeof(void *) == 8, "scrypt requires 64-bit pointers");
_Static_assert(sizeof(size_t) == 8, "scrypt requires 64-bit size_t");
_Static_assert(sizeof(uint64_t) == 8, "scrypt requires 64-bit lengths");
_Static_assert(sizeof(int32_t) == 4, "scrypt requires 32-bit status");

#if defined(_WIN32) && !defined(JADREN_SCRYPT_TEST_UNSUPPORTED)
#define JADREN_SCRYPT_WINDOWS 1
#endif

typedef uint16_t JadrenScryptWchar;
typedef uint32_t JadrenScryptDword;
typedef intptr_t(__stdcall *JadrenScryptFarproc)(void);

#if defined(JADREN_SCRYPT_WINDOWS)
#if defined(JADREN_SCRYPT_TEST_WINDOWS)
#define SCRYPT_OS(name) jadren_scrypt_test_##name
#define SCRYPT_IMPORT
#else
#define SCRYPT_OS(name) name
#define SCRYPT_IMPORT __declspec(dllimport)
#endif
SCRYPT_IMPORT JadrenScryptDword __stdcall
SCRYPT_OS(GetEnvironmentVariableW)(const JadrenScryptWchar *,
                                   JadrenScryptWchar *, JadrenScryptDword);
SCRYPT_IMPORT void *__stdcall
SCRYPT_OS(LoadLibraryExW)(const JadrenScryptWchar *, void *, JadrenScryptDword);
SCRYPT_IMPORT int32_t __stdcall SCRYPT_OS(FreeLibrary)(void *);
SCRYPT_IMPORT JadrenScryptFarproc __stdcall
SCRYPT_OS(GetProcAddress)(void *, const char *);
SCRYPT_IMPORT void __stdcall SCRYPT_OS(OutputDebugStringA)(const char *);
#endif

typedef struct JadrenOpenSslParam {
  const char *key;
  unsigned int data_type;
  void *data;
  size_t data_size;
  size_t return_size;
} JadrenOpenSslParam;

typedef void *(__cdecl *JadrenOpenSslKdfFetchFn)(void *, const char *,
                                                 const char *);
typedef void *(__cdecl *JadrenOpenSslKdfContextNewFn)(void *);
typedef int32_t(__cdecl *JadrenOpenSslKdfDeriveFn)(void *, unsigned char *,
                                                   size_t,
                                                   const JadrenOpenSslParam *);
typedef void(__cdecl *JadrenOpenSslKdfContextFreeFn)(void *);
typedef void(__cdecl *JadrenOpenSslKdfFreeFn)(void *);
typedef unsigned long(__cdecl *JadrenOpenSslVersionFn)(void);

enum {
  JADREN_SCRYPT_PARAM_UNSIGNED_INTEGER = 2,
  JADREN_SCRYPT_PARAM_OCTET_STRING = 5,
  JADREN_SCRYPT_LOAD_DLL_LOAD_DIR = 0x00000100,
  JADREN_SCRYPT_LOAD_SYSTEM32 = 0x00000800,
  JADREN_SCRYPT_OPENSSL_VERSION_3_5_9 = 0x30500090u
};

static _Atomic int32_t jadren_scrypt_inflight = 0;

static void scrypt_wipe(uint8_t *data, uint64_t length) {
  volatile uint8_t *bytes = data;
  uint64_t index;
  for (index = 0; index < length; ++index) {
    bytes[index] = 0;
  }
}

static int scrypt_range(const uint8_t *data, uint64_t length) {
  if (length == 0) {
    return 1;
  }
  if (data == NULL) {
    return 0;
  }
  return (uintptr_t)data <= UINTPTR_MAX - (uintptr_t)(length - 1);
}

static int scrypt_overlaps(const uint8_t *left, uint64_t left_length,
                           const uint8_t *right, uint64_t right_length) {
  uintptr_t left_first;
  uintptr_t right_first;
  uintptr_t left_last;
  uintptr_t right_last;
  if (left_length == 0 || right_length == 0) {
    return 0;
  }
  left_first = (uintptr_t)left;
  right_first = (uintptr_t)right;
  left_last = left_first + (uintptr_t)(left_length - 1);
  right_last = right_first + (uintptr_t)(right_length - 1);
  return left_first <= right_last && right_first <= left_last;
}

static int32_t scrypt_invalid(uint8_t *output, uint64_t output_length,
                              const uint8_t *password, uint64_t password_length,
                              const uint8_t *salt, uint64_t salt_length) {
  if (password_length > 1024 || salt_length != 16 || output_length != 64 ||
      !scrypt_range(password, password_length) ||
      !scrypt_range(salt, salt_length) ||
      !scrypt_range(output, output_length)) {
    return 1;
  }
  if (scrypt_overlaps(output, output_length, password, password_length) ||
      scrypt_overlaps(output, output_length, salt, salt_length)) {
    return 1;
  }
  return 0;
}

#if defined(JADREN_SCRYPT_WINDOWS)
static void scrypt_log_failure(const char *stage) {
  static const char prefix[] = "jadren scrypt stage=";
  static const char suffix[] = " status=failed\r\n";
  char line[80];
  size_t cursor = 0;
  size_t index;
  for (index = 0; prefix[index] != 0 && cursor < sizeof(line) - 1; ++index) {
    line[cursor++] = prefix[index];
  }
  index = 0;
  while (stage[index] != 0 && cursor < sizeof(line) - 2) {
    line[cursor++] = stage[index++];
  }
  for (index = 0; suffix[index] != 0 && cursor < sizeof(line) - 1; ++index) {
    line[cursor++] = suffix[index];
  }
  line[cursor] = 0;
  SCRYPT_OS(OutputDebugStringA)(line);
}

static JadrenScryptWchar scrypt_fold(JadrenScryptWchar value) {
  if (value >= (JadrenScryptWchar)'A' && value <= (JadrenScryptWchar)'Z') {
    return (JadrenScryptWchar)(value + ('a' - 'A'));
  }
  return value;
}

static int scrypt_is_library_name(const JadrenScryptWchar *path,
                                  uint32_t length) {
  static const JadrenScryptWchar name[] = L"libcrypto-3-x64.dll";
  const uint32_t name_length = (uint32_t)(sizeof(name) / sizeof(name[0]) - 1);
  uint32_t start;
  uint32_t index;
  if (length < name_length) {
    return 0;
  }
  start = length - name_length;
  if (start != 0 && path[start - 1] != (JadrenScryptWchar)'\\') {
    return 0;
  }
  for (index = 0; index < name_length; ++index) {
    if (scrypt_fold(path[start + index]) != scrypt_fold(name[index])) {
      return 0;
    }
  }
  return 1;
}

static int scrypt_is_absolute(const JadrenScryptWchar *path, uint32_t length) {
  int drive = length >= 3 && path[1] == (JadrenScryptWchar)':' &&
              path[2] == (JadrenScryptWchar)'\\' &&
              ((path[0] >= (JadrenScryptWchar)'A' &&
                path[0] <= (JadrenScryptWchar)'Z') ||
               (path[0] >= (JadrenScryptWchar)'a' &&
                path[0] <= (JadrenScryptWchar)'z'));
  int unc = length >= 5 && path[0] == (JadrenScryptWchar)'\\' &&
            path[1] == (JadrenScryptWchar)'\\';
  return drive || unc;
}

static void *scrypt_load_configured(void) {
  static const JadrenScryptWchar variable[] = L"JADREN_SCRYPT_OPENSSL_DLL";
  JadrenScryptWchar path[1024];
  JadrenScryptDword length = SCRYPT_OS(GetEnvironmentVariableW)(
      variable, path, (JadrenScryptDword)(sizeof(path) / sizeof(path[0])));
  if (length == 0 || length >= sizeof(path) / sizeof(path[0]) ||
      path[length] != 0 || !scrypt_is_absolute(path, length) ||
      !scrypt_is_library_name(path, length)) {
    return NULL;
  }
  return SCRYPT_OS(LoadLibraryExW)(path, NULL,
                                   JADREN_SCRYPT_LOAD_DLL_LOAD_DIR |
                                       JADREN_SCRYPT_LOAD_SYSTEM32);
}

static void *scrypt_resolve(void *module, const char *name) {
  return (void *)SCRYPT_OS(GetProcAddress)(module, name);
}

static void scrypt_parameter(JadrenOpenSslParam *parameter, const char *key,
                             unsigned int data_type, void *data,
                             size_t data_size) {
  parameter->key = key;
  parameter->data_type = data_type;
  parameter->data = data;
  parameter->data_size = data_size;
  parameter->return_size = 0;
}

static int32_t scrypt_provider(const uint8_t *password,
                               uint64_t password_length, const uint8_t *salt,
                               uint8_t staged[64]) {
  static const uint8_t empty_password = 0;
  static const char openssl_version_name[] = "OpenSSL_version_num";
  static const char kdf_fetch_name[] = "EVP_KDF_fetch";
  static const char kdf_context_new_name[] = "EVP_KDF_CTX_new";
  static const char kdf_derive_name[] = "EVP_KDF_derive";
  static const char kdf_context_free_name[] = "EVP_KDF_CTX_free";
  static const char kdf_free_name[] = "EVP_KDF_free";
  void *module = NULL;
  void *kdf = NULL;
  void *context = NULL;
  JadrenOpenSslVersionFn version;
  JadrenOpenSslKdfFetchFn fetch;
  JadrenOpenSslKdfContextNewFn context_new;
  JadrenOpenSslKdfDeriveFn derive;
  JadrenOpenSslKdfContextFreeFn context_free;
  JadrenOpenSslKdfFreeFn kdf_free;
  uint64_t n = 16384;
  uint64_t maxmem_bytes = 32u * 1024u * 1024u;
  uint32_t r = 8;
  uint32_t p = 1;
  JadrenOpenSslParam parameters[7];
  uint32_t index;
  int32_t status = -2;

  module = scrypt_load_configured();
  if (module == NULL) {
    scrypt_log_failure("load");
    return -2;
  }
  version =
      (JadrenOpenSslVersionFn)scrypt_resolve(module, openssl_version_name);
  fetch = (JadrenOpenSslKdfFetchFn)scrypt_resolve(module, kdf_fetch_name);
  context_new = (JadrenOpenSslKdfContextNewFn)scrypt_resolve(
      module, kdf_context_new_name);
  derive = (JadrenOpenSslKdfDeriveFn)scrypt_resolve(module, kdf_derive_name);
  context_free = (JadrenOpenSslKdfContextFreeFn)scrypt_resolve(
      module, kdf_context_free_name);
  kdf_free = (JadrenOpenSslKdfFreeFn)scrypt_resolve(module, kdf_free_name);
  if (version == NULL || fetch == NULL || context_new == NULL ||
      derive == NULL || context_free == NULL || kdf_free == NULL) {
    scrypt_log_failure("symbols");
    goto cleanup;
  }
  if ((uint32_t)version() != JADREN_SCRYPT_OPENSSL_VERSION_3_5_9) {
    scrypt_log_failure("version");
    goto cleanup;
  }
  kdf = fetch(NULL, "SCRYPT", NULL);
  if (kdf == NULL) {
    scrypt_log_failure("provider");
    goto cleanup;
  }
  context = context_new(kdf);
  if (context == NULL) {
    scrypt_log_failure("context");
    goto cleanup;
  }

  scrypt_parameter(&parameters[0], "pass", JADREN_SCRYPT_PARAM_OCTET_STRING,
                   (void *)(password_length == 0 ? &empty_password : password),
                   (size_t)password_length);
  scrypt_parameter(&parameters[1], "salt", JADREN_SCRYPT_PARAM_OCTET_STRING,
                   (void *)salt, 16);
  scrypt_parameter(&parameters[2], "n", JADREN_SCRYPT_PARAM_UNSIGNED_INTEGER,
                   &n, sizeof(n));
  scrypt_parameter(&parameters[3], "r", JADREN_SCRYPT_PARAM_UNSIGNED_INTEGER,
                   &r, sizeof(r));
  scrypt_parameter(&parameters[4], "p", JADREN_SCRYPT_PARAM_UNSIGNED_INTEGER,
                   &p, sizeof(p));
  scrypt_parameter(&parameters[5], "maxmem_bytes",
                   JADREN_SCRYPT_PARAM_UNSIGNED_INTEGER, &maxmem_bytes,
                   sizeof(maxmem_bytes));
  parameters[6].key = NULL;
  parameters[6].data_type = 0;
  parameters[6].data = NULL;
  parameters[6].data_size = 0;
  parameters[6].return_size = 0;
  for (index = 0; index < 64; ++index) {
    staged[index] = 0;
  }
  if (derive(context, staged, 64, parameters) != 1) {
    scrypt_log_failure("derive");
    goto cleanup;
  }
  status = 0;

cleanup:
  if (context != NULL) {
    context_free(context);
    context = NULL;
  }
  if (kdf != NULL) {
    kdf_free(kdf);
    kdf = NULL;
  }
  if (!SCRYPT_OS(FreeLibrary)(module)) {
    scrypt_log_failure("cleanup");
    status = -2;
  }
  return status;
}
#endif

int32_t crypto_password_scrypt_dotaznik_v1_exact(
    const uint8_t *password, uint64_t password_length, const uint8_t *salt,
    uint64_t salt_length, uint8_t *output, uint64_t output_length) {
  uint8_t staged[64];
  uint64_t index;
  int32_t expected = 0;
  int32_t status = -2;
  if (scrypt_invalid(output, output_length, password, password_length, salt,
                     salt_length)) {
    return -1;
  }
#if defined(JADREN_SCRYPT_WINDOWS)
  if (!atomic_compare_exchange_strong_explicit(
          &jadren_scrypt_inflight, &expected, 1, memory_order_acquire,
          memory_order_relaxed)) {
    scrypt_log_failure("admission");
    scrypt_wipe(output, output_length);
    return -2;
  }
  for (index = 0; index < sizeof(staged); ++index) {
    staged[index] = 0;
  }
  status = scrypt_provider(password, password_length, salt, staged);
  if (status == 0) {
    for (index = 0; index < sizeof(staged); ++index) {
      output[index] = staged[index];
    }
  } else {
    scrypt_wipe(output, output_length);
  }
  scrypt_wipe(staged, sizeof(staged));
  atomic_store_explicit(&jadren_scrypt_inflight, 0, memory_order_release);
  return status;
#else
  (void)password;
  (void)salt;
  (void)index;
  (void)staged;
  (void)status;
  return -3;
#endif
}

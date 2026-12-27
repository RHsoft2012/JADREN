/* Private CLI CSPRNG boundary. See JADREN_SERVER_CRYPTO_IMPLEMENTATION_DECISION.
 * Only the two reviewed 64-bit native host profiles are implemented. Borrowed
 * output must remain live and exclusively writable for this synchronous call.
 * No tokens, secrets, logging, fallback provider or persistent handle live here.
 * Test defines select isolated compile-time doubles; production has no switch.
 */
#include <stddef.h>
#include <stdint.h>

_Static_assert(sizeof(void *) == 8, "crypto requires a 64-bit host pointer");
_Static_assert(sizeof(size_t) == 8, "crypto requires 64-bit size_t");
_Static_assert(sizeof(uint64_t) == 8, "crypto requires 64-bit length");
_Static_assert(sizeof(int32_t) == 4, "crypto requires 32-bit status");

#if defined(JADREN_CRYPTO_TEST_UNSUPPORTED)
#define JADREN_CRYPTO_UNSUPPORTED 1
#elif defined(JADREN_CRYPTO_TEST_LINUX) || defined(__linux__)
#define JADREN_CRYPTO_LINUX 1
#elif defined(_WIN32)
#define JADREN_CRYPTO_WINDOWS 1
#else
#define JADREN_CRYPTO_UNSUPPORTED 1
#endif

/* Invalid shapes are never touched. All returned provider failures clear the
 * whole original valid view, including any prefix already written. Volatile
 * writes intentionally prevent optimization into a removable/CRT memset.
 * This is not a guarantee for process crash, kill, cancellation or stale raw
 * pointers; host/lifetime preconditions remain part of the reviewed contract.
 */
static int32_t crypto_failure(uint8_t *output, uint64_t length, int32_t status) {
    volatile uint8_t *bytes = output;
    uint64_t index;
    for (index = 0; index < length; ++index) {
        bytes[index] = 0;
    }
    return status;
}

#if defined(JADREN_CRYPTO_WINDOWS)
/* Freestanding, SDK-compatible declarations; no Windows SDK or CRT dependency
 * in the production object. The SDK parity gate checks these widths and the
 * typed CNG function pointer against the installed SDK on a matching host.
 */
typedef unsigned int JadrenCryptoUint;
typedef unsigned long JadrenCryptoDword;
typedef unsigned long JadrenCryptoUlong;
typedef long JadrenCryptoNtstatus;
typedef int JadrenCryptoBool;
typedef wchar_t JadrenCryptoWchar;
typedef intptr_t(__stdcall *JadrenCryptoFarproc)(void);
typedef JadrenCryptoNtstatus(__stdcall *JadrenCryptoRngFn)(void *, uint8_t *, JadrenCryptoUlong,
                                                           JadrenCryptoUlong);
_Static_assert(sizeof(JadrenCryptoWchar) == 2, "Windows UTF16 units");
_Static_assert(sizeof(JadrenCryptoDword) == 4, "Windows DWORD width");
_Static_assert(sizeof(JadrenCryptoUlong) == 4, "CNG ULONG width");
_Static_assert(sizeof(JadrenCryptoNtstatus) == 4, "CNG NTSTATUS width");
_Static_assert(sizeof(JadrenCryptoBool) == 4, "Windows BOOL width");
_Static_assert(sizeof(JadrenCryptoRngFn) == 8, "Windows function pointer width");

#if defined(JADREN_CRYPTO_TEST_WINDOWS)
#define CRYPTO_OS(name) jadren_crypto_test_##name
#define CRYPTO_IMPORT
#else
#define CRYPTO_OS(name) name
#define CRYPTO_IMPORT __declspec(dllimport)
#endif
CRYPTO_IMPORT JadrenCryptoUint __stdcall CRYPTO_OS(GetSystemDirectoryW)(JadrenCryptoWchar *,
                                                                        JadrenCryptoUint);
CRYPTO_IMPORT void *__stdcall CRYPTO_OS(LoadLibraryExW)(const JadrenCryptoWchar *, void *,
                                                        JadrenCryptoDword);
CRYPTO_IMPORT JadrenCryptoDword __stdcall CRYPTO_OS(GetModuleFileNameW)(void *, JadrenCryptoWchar *,
                                                                        JadrenCryptoDword);
CRYPTO_IMPORT JadrenCryptoFarproc __stdcall CRYPTO_OS(GetProcAddress)(void *, const char *);
CRYPTO_IMPORT JadrenCryptoBool __stdcall CRYPTO_OS(FreeLibrary)(void *);

static JadrenCryptoWchar crypto_ascii_fold(JadrenCryptoWchar value) {
    if (value >= (JadrenCryptoWchar)'A' && value <= (JadrenCryptoWchar)'Z') {
        return (JadrenCryptoWchar)(value + ('a' - 'A'));
    }
    return value;
}

static int32_t crypto_windows_fill(uint8_t *output, uint64_t length) {
    /* 2 * 512 UTF16 units keep local storage below one Windows stack page.
     * Each exact API count and terminator is checked before using the path.
     * ASCII case differences are accepted; alternative short/Unicode path
     * spellings fail closed rather than adding a normalizing filesystem API.
     */
    JadrenCryptoWchar requested[512];
    JadrenCryptoWchar observed[512];
    static const JadrenCryptoWchar suffix[] = L"bcrypt.dll";
    JadrenCryptoUint directory_length;
    JadrenCryptoDword observed_length;
    uint32_t index;
    uint32_t path_length;
    void *module;
    JadrenCryptoFarproc address;
    JadrenCryptoRngFn provider;
    int32_t status = -2;
    /* Poison terminator candidates so incomplete API writes cannot be read as
     * a valid C string. No memset or hidden CRT dependency is introduced.
     */
    for (index = 0; index < 512; ++index) {
        requested[index] = (JadrenCryptoWchar)0xffff;
        observed[index] = (JadrenCryptoWchar)0xffff;
    }
    directory_length = CRYPTO_OS(GetSystemDirectoryW)(requested, 512);
    if (directory_length == 0 || directory_length >= 512 || requested[directory_length] != 0) {
        return crypto_failure(output, length, -2);
    }
    /* The system API supplies an absolute directory. Reject unexpected shape
     * instead of allowing a relative loader search; no environment paths.
     * A rooted drive path or a nonempty UNC path is accepted from trusted OS.
     */
    if (!((directory_length >= 3 && requested[1] == ':' && requested[2] == '\\' &&
           ((requested[0] >= 'A' && requested[0] <= 'Z') ||
            (requested[0] >= 'a' && requested[0] <= 'z'))) ||
          (directory_length >= 5 && requested[0] == '\\' && requested[1] == '\\'))) {
        return crypto_failure(output, length, -2);
    }
    for (index = 0; index < directory_length; ++index) {
        if (requested[index] == 0) {
            return crypto_failure(output, length, -2);
        }
    }
    path_length = directory_length;
    if (requested[path_length - 1] != '\\') {
        if (path_length + 1 >= 512) {
            return crypto_failure(output, length, -2);
        }
        requested[path_length++] = '\\';
    }
    /* Ten filename units plus the NUL; check before the first append write. */
    if (path_length + 11 > 512) {
        return crypto_failure(output, length, -2);
    }
    for (index = 0; index < 11; ++index) {
        requested[path_length + index] = suffix[index];
    }
    path_length += 10;
    module = CRYPTO_OS(LoadLibraryExW)(requested, NULL, 0x00000800UL);
    if (module == NULL) {
        return crypto_failure(output, length, -2);
    }
    /* A held reference keeps the module alive through lookup and synchronous
     * use. This post-load check cannot undo foreign DllMain execution; CLI
     * host policy excludes .local/SxS redirection and injected modules.
     */
    observed_length = CRYPTO_OS(GetModuleFileNameW)(module, observed, 512);
    if (observed_length != 0 && observed_length < 512 && observed_length == path_length &&
        observed[observed_length] == 0) {
        for (index = 0; index < path_length; ++index) {
            if (crypto_ascii_fold(requested[index]) != crypto_ascii_fold(observed[index])) {
                break;
            }
        }
        if (index == path_length) {
            address = CRYPTO_OS(GetProcAddress)(module, "BCryptGenRandom");
            if (address != NULL) {
                provider = (JadrenCryptoRngFn)address;
                if (provider(NULL, output, (JadrenCryptoUlong)length, 0x00000002UL) == 0) {
                    status = 0;
                }
            }
        }
    }
    /* Exactly one release for each successful load, including rejected paths.
     * A failed OS unload cannot be repaired here; refuse the output anyway.
     */
    if (CRYPTO_OS(FreeLibrary)(module) == 0) {
        status = -2;
    }
    if (status != 0) {
        return crypto_failure(output, length, status);
    }
    return 0;
}
#endif

#if defined(JADREN_CRYPTO_LINUX)
#if defined(JADREN_CRYPTO_TEST_LINUX)
/* Windows-hosted test double executes retry logic, not a Linux OS syscall. */
typedef int64_t JadrenCryptoReadCount;
extern JadrenCryptoReadCount jadren_crypto_test_getrandom(void *, size_t, unsigned int);
extern int jadren_crypto_test_errno(void);
#define CRYPTO_GETRANDOM jadren_crypto_test_getrandom
#define CRYPTO_ERRNO() jadren_crypto_test_errno()
#define CRYPTO_EINTR 4
#else
#include <errno.h>
#include <sys/random.h>
typedef ssize_t JadrenCryptoReadCount;
_Static_assert(sizeof(ssize_t) == 8, "Linux signed provider count width");
#define CRYPTO_GETRANDOM getrandom
#define CRYPTO_ERRNO() errno
#define CRYPTO_EINTR EINTR
#endif

static int32_t crypto_linux_fill(uint8_t *output, uint64_t length) {
    uint64_t filled = 0;
    unsigned int attempt;
    /* Flags zero may block during early boot. The eight-call budget bounds
     * attempts, never latency. This host profile forbids POSIX cancellation.
     */
    for (attempt = 0; attempt < 8; ++attempt) {
        size_t remaining = (size_t)(length - filled);
        JadrenCryptoReadCount count = CRYPTO_GETRANDOM(output + filled, remaining, 0);
        if (count == -1) {
            int provider_errno = CRYPTO_ERRNO();
            if (provider_errno == CRYPTO_EINTR) {
                continue;
            }
            return crypto_failure(output, length, -2);
        }
        if (count <= 0 || (uint64_t)count > (uint64_t)remaining) {
            return crypto_failure(output, length, -2);
        }
        filled += (uint64_t)count;
        if (filled == length) {
            return 0;
        }
    }
    return crypto_failure(output, length, -2);
}
#endif

int32_t crypto_random_bytes_exact(uint8_t *output_data, uint64_t output_length) {
    if (output_length == 0 || output_length > 4096 || output_data == NULL) {
        return -1;
    }
    if ((uintptr_t)output_data > UINTPTR_MAX - (uintptr_t)(output_length - 1)) {
        return -1;
    }
#if defined(JADREN_CRYPTO_WINDOWS)
    return crypto_windows_fill(output_data, output_length);
#elif defined(JADREN_CRYPTO_LINUX)
    return crypto_linux_fill(output_data, output_length);
#else
    return crypto_failure(output_data, output_length, -3);
#endif
}

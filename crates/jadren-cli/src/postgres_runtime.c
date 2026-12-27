/* Approved private Windows-only PostgreSQL adapter implementation.
 * See JADREN_SERVER_POSTGRES_IMPLEMENTATION_DECISION.md.
 * No public Rust ABI, borrowed-pointer retention, unwind, environment switch,
 * production fallback, CRT string routine or hard wall-clock/memory claim.
 */
#include <stddef.h>
#include <stdint.h>

_Static_assert(sizeof(void *) == 8, "private runtime requires 64-bit pointers");
_Static_assert(sizeof(size_t) == 8, "private runtime requires 64-bit size_t");
_Static_assert(sizeof(uint64_t) == 8, "private runtime requires uint64_t");
_Static_assert(sizeof(int32_t) == 4, "private runtime requires int32_t");

#define PG_SLOT_COUNT 8u
#define PG_SCRATCH_CAP 65536u
#define PG_MAX_GENERATION UINT64_C(0x00ffffffffffffff)

static void pg_wipe(uint8_t *bytes, uint64_t length) {
    volatile uint8_t *target = bytes;
    uint64_t index;
    for (index = 0; index < length; ++index) target[index] = 0;
}

/* Volatile writes prevent an implicit CRT memcpy dependency in freestanding
 * code. This concerns private staging, not provider or caller memory erasure. */
static void pg_copy(uint8_t *target, const uint8_t *source, uint64_t length) {
    volatile uint8_t *output = target;
    uint64_t index;
    for (index = 0; index < length; ++index) output[index] = source[index];
}

static int pg_range(const void *pointer, uint64_t length) {
    uintptr_t start;
    if (length == 0) return 1;
    if (pointer == NULL) return 0;
    start = (uintptr_t)pointer;
    return start <= UINTPTR_MAX - (length - 1);
}

static int pg_overlap(const void *left, uint64_t left_length,
                      const void *right, uint64_t right_length) {
    uintptr_t l, r;
    if (left_length == 0 || right_length == 0) return 0;
    l = (uintptr_t)left;
    r = (uintptr_t)right;
    return l <= r + right_length - 1 && r <= l + left_length - 1;
}

static uint16_t pg_read16(const uint8_t *bytes) {
    return (uint16_t)(((uint16_t)bytes[0] << 8) | bytes[1]);
}
static uint32_t pg_read32(const uint8_t *bytes) {
    return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
           ((uint32_t)bytes[2] << 8) | bytes[3];
}
static void pg_write16(uint8_t *bytes, uint16_t value) {
    bytes[0] = (uint8_t)(value >> 8);
    bytes[1] = (uint8_t)value;
}
static void pg_write32(uint8_t *bytes, uint32_t value) {
    uint32_t index;
    for (index = 0; index < 4; ++index)
        bytes[index] = (uint8_t)(value >> (24 - index * 8));
}
static void pg_write64(uint8_t *bytes, uint64_t value) {
    uint32_t index;
    for (index = 0; index < 8; ++index)
        bytes[index] = (uint8_t)(value >> (56 - index * 8));
}

/* Strict scalar decoder: no NUL, overlong forms, surrogate or > U+10ffff. */
static int pg_decode(const uint8_t *bytes, uint64_t length,
                     uint64_t *position, uint32_t *scalar) {
    uint64_t cursor = *position;
    uint32_t value, minimum, extra, index;
    uint8_t first;
    if (cursor >= length) return 0;
    first = bytes[cursor++];
    if (first > 0 && first < 128) {
        *position = cursor;
        *scalar = first;
        return 1;
    }
    if (first >= 0xc2 && first <= 0xdf) {
        extra = 1; minimum = 0x80; value = first & 0x1f;
    } else if (first >= 0xe0 && first <= 0xef) {
        extra = 2; minimum = 0x800; value = first & 0x0f;
    } else if (first >= 0xf0 && first <= 0xf4) {
        extra = 3; minimum = 0x10000; value = first & 0x07;
    } else return 0;
    if (length - cursor < extra) return 0;
    for (index = 0; index < extra; ++index) {
        uint8_t next = bytes[cursor++];
        if ((next & 0xc0) != 0x80) return 0;
        value = (value << 6) | (next & 0x3f);
    }
    if (value < minimum || value > 0x10ffff ||
        (value >= 0xd800 && value <= 0xdfff)) return 0;
    *position = cursor;
    *scalar = value;
    return 1;
}
static int pg_utf8(const uint8_t *bytes, uint64_t length) {
    uint64_t position = 0;
    uint32_t scalar;
    while (position < length)
        if (!pg_decode(bytes, length, &position, &scalar)) return 0;
    return 1;
}
static int pg_equal_bytes(const uint8_t *bytes, uint64_t length,
                          const char *literal) {
    uint64_t index;
    for (index = 0; index < length; ++index)
        if (literal[index] == 0 || bytes[index] != (uint8_t)literal[index]) return 0;
    return literal[length] == 0;
}

/* Windows v1 paths are drive-absolute with explicit backslashes. Unicode is
 * decoded without ACP, normalization or Unicode case folding. */
static int pg_path(const uint8_t *bytes, uint64_t length,
                   uint16_t *output, uint32_t *units) {
    uint64_t index, component, position;
    uint32_t count = 0, scalar;
    if (length < 3 || !((bytes[0] >= 'A' && bytes[0] <= 'Z') ||
                       (bytes[0] >= 'a' && bytes[0] <= 'z')) ||
        bytes[1] != ':' || bytes[2] != '\\') return 0;
    component = 3;
    for (index = 3; index <= length; ++index) {
        if (index == length || bytes[index] == '\\') {
            uint64_t part = index - component;
            if ((part == 1 && bytes[component] == '.') ||
                (part == 2 && bytes[component] == '.' && bytes[component + 1] == '.'))
                return 0;
            component = index + 1;
        }
        if (index < length && (bytes[index] == '/' || bytes[index] == ':' ||
                              bytes[index] < 32 || bytes[index] == 127)) return 0;
    }
    position = 0;
    while (position < length) {
        if (!pg_decode(bytes, length, &position, &scalar)) return 0;
        if (scalar <= 0xffff) {
            if (count >= 511) return 0;
            if (output != NULL) output[count] = (uint16_t)scalar;
            ++count;
        } else {
            if (count > 509) return 0;
            scalar -= 0x10000;
            if (output != NULL) {
                output[count] = (uint16_t)(0xd800 + (scalar >> 10));
                output[count + 1] = (uint16_t)(0xdc00 + (scalar & 0x3ff));
            }
            count += 2;
        }
    }
    if (output != NULL) output[count] = 0;
    *units = count;
    return 1;
}
static int pg_ipv4(const uint8_t *bytes, uint64_t length) {
    uint64_t position = 0;
    uint32_t part;
    for (part = 0; part < 4; ++part) {
        uint32_t value = 0, digits = 0;
        while (position < length && bytes[position] != '.') {
            uint8_t next = bytes[position++];
            if (next < '0' || next > '9' || ++digits > 3) return 0;
            value = value * 10 + (next - '0');
        }
        if (digits == 0 || value > 255) return 0;
        if (part < 3) {
            if (position >= length || bytes[position++] != '.') return 0;
        } else if (position != length) return 0;
    }
    return 1;
}
static int pg_hostname(const uint8_t *bytes, uint64_t length) {
    uint64_t index;
    uint32_t label = 0;
    for (index = 0; index < length; ++index) {
        uint8_t next = bytes[index];
        if (next == '.') {
            if (label == 0) return 0;
            label = 0;
        } else {
            if (!((next >= 'A' && next <= 'Z') || (next >= 'a' && next <= 'z') ||
                  (next >= '0' && next <= '9') || next == '-') || ++label > 63)
                return 0;
        }
    }
    return label != 0;
}

typedef struct JadrenPgConfig {
    const uint8_t *fields[8];
    uint16_t lengths[8];
    uint16_t port;
    uint8_t mode;
    uint32_t bundle_units;
} JadrenPgConfig;

static int32_t pg_config(const uint8_t *bytes, uint64_t length,
                          JadrenPgConfig *config) {
    static const uint16_t minimum[8] = {1, 1, 1, 1, 1, 1, 0, 1};
    static const uint16_t maximum[8] = {1024, 15, 253, 128, 128, 1024, 1023, 1023};
    uint64_t position = 8;
    uint32_t index, units;
    if (length < 24 || length > 4096 || !pg_range(bytes, length) ||
        bytes[0] != 'P' || bytes[1] != 'G' || bytes[2] != 'C' || bytes[3] != '1' ||
        bytes[4] > 1 || bytes[7] != 0) return -1;
    config->mode = bytes[4];
    config->port = pg_read16(bytes + 5);
    if (config->port == 0) return -1;
    for (index = 0; index < 8; ++index) {
        uint16_t size;
        if (length - position < 2) return -1;
        size = pg_read16(bytes + position);
        position += 2;
        if (size < minimum[index] || size > maximum[index] || length - position < size)
            return -1;
        config->fields[index] = bytes + position;
        config->lengths[index] = size;
        if (!pg_utf8(bytes + position, size)) return -1;
        position += size;
    }
    if (position != length ||
        !pg_path(config->fields[0], config->lengths[0], NULL, &config->bundle_units) ||
        config->bundle_units + 20 > 511 ||
        !pg_path(config->fields[7], config->lengths[7], NULL, &units) ||
        !pg_ipv4(config->fields[1], config->lengths[1]) ||
        !pg_hostname(config->fields[2], config->lengths[2])) return -1;
    if (config->lengths[6] != 0 &&
        !pg_path(config->fields[6], config->lengths[6], NULL, &units)) return -1;
    if (config->mode == 0) {
        if (!pg_equal_bytes(config->fields[1], config->lengths[1], "127.0.0.1") ||
            !pg_equal_bytes(config->fields[2], config->lengths[2], "127.0.0.1") ||
            config->lengths[6] != 0) return -12;
    } else if (config->lengths[6] == 0) return -12;
    return 0;
}

typedef struct JadrenPgParams {
    uint16_t count;
    uint32_t types[16];
    const uint8_t *values[16];
    int lengths[16];
    int formats[16];
    uint8_t nulls[16];
} JadrenPgParams;

static int pg_params(const uint8_t *bytes, uint64_t length,
                     JadrenPgParams *params) {
    uint64_t position = 8;
    uint32_t index;
    if (length < 8 || length > PG_SCRATCH_CAP || !pg_range(bytes, length) ||
        bytes[0] != 'P' || bytes[1] != 'G' || bytes[2] != 'P' || bytes[3] != '1' ||
        pg_read16(bytes + 6) != 0) return 0;
    params->count = pg_read16(bytes + 4);
    if (params->count > 16) return 0;
    for (index = 0; index < params->count; ++index) {
        uint32_t size;
        if (length - position < 10) return 0;
        params->types[index] = pg_read32(bytes + position);
        params->formats[index] = bytes[position + 4];
        params->nulls[index] = bytes[position + 5];
        size = pg_read32(bytes + position + 6);
        position += 10;
        if (params->formats[index] > 1 || params->nulls[index] > 1 ||
            size > length - position || (params->nulls[index] && size != 0)) return 0;
        params->values[index] = bytes + position;
        params->lengths[index] = (int)size;
        if (params->formats[index] == 0 && !pg_utf8(bytes + position, size)) return 0;
        position += size;
    }
    return position == length;
}

#if defined(_WIN32) && !defined(JADREN_POSTGRES_TEST_UNSUPPORTED)

/* Windows STRICT opaque module tag and pinned SDK scalar types. The enum
 * return ABI is int for the pinned MSVC target and must pass full SDK parity. */
typedef unsigned long JadrenPgDword;
typedef int JadrenPgBool;
typedef wchar_t JadrenPgWchar;
struct HINSTANCE__;
typedef struct HINSTANCE__ *JadrenPgModule;
typedef intptr_t (__stdcall *JadrenPgFarproc)(void);
struct pg_conn;
struct pg_result;
struct ossl_init_settings_st;
typedef struct pg_conn JadrenPgConn;
typedef struct pg_result JadrenPgResult;
typedef struct ossl_init_settings_st JadrenPgInitSettings;
typedef void (*JadrenPgNoticeFn)(void *, const JadrenPgResult *);
typedef JadrenPgConn *(*JadrenPgConnectStartFn)(const char *const *, const char *const *, int);
typedef int (*JadrenPgConnectPollFn)(JadrenPgConn *);
typedef int (*JadrenPgStatusFn)(const JadrenPgConn *);
typedef int (*JadrenPgSocketFn)(const JadrenPgConn *);
typedef int (*JadrenPgSocketPollFn)(int, int, int, int64_t);
typedef int (*JadrenPgNonblockingFn)(JadrenPgConn *, int);
typedef int (*JadrenPgIsNonblockingFn)(const JadrenPgConn *);
typedef JadrenPgNoticeFn (*JadrenPgNoticeSetterFn)(JadrenPgConn *, JadrenPgNoticeFn, void *);
typedef void (*JadrenPgFinishFn)(JadrenPgConn *);
typedef int (*JadrenPgSendFn)(JadrenPgConn *, const char *, int, const unsigned int *,
                            const char *const *, const int *, const int *, int);
typedef int (*JadrenPgConnStepFn)(JadrenPgConn *);
typedef JadrenPgResult *(*JadrenPgGetResultFn)(JadrenPgConn *);
typedef int (*JadrenPgResultStatusFn)(const JadrenPgResult *);
typedef int (*JadrenPgResultCountFn)(const JadrenPgResult *);
typedef int (*JadrenPgFieldFormatFn)(const JadrenPgResult *, int);
typedef unsigned int (*JadrenPgFieldTypeFn)(const JadrenPgResult *, int);
typedef int (*JadrenPgFieldIntFn)(const JadrenPgResult *, int, int);
typedef char *(*JadrenPgFieldValueFn)(const JadrenPgResult *, int, int);
typedef char *(*JadrenPgResultTextFn)(JadrenPgResult *);
typedef char *(*JadrenPgErrorFieldFn)(const JadrenPgResult *, int);
typedef void (*JadrenPgClearFn)(JadrenPgResult *);
typedef int (*JadrenPgTransactionStatusFn)(const JadrenPgConn *);
typedef int (*JadrenPgVersionFn)(void);
typedef int (*JadrenPgSslInitFn)(uint64_t, const JadrenPgInitSettings *);
typedef unsigned long (*JadrenPgSslVersionFn)(void);

_Static_assert(sizeof(JadrenPgWchar) == 2, "Windows WCHAR width");
_Static_assert(sizeof(JadrenPgDword) == 4, "Windows DWORD width");
_Static_assert(sizeof(unsigned int) == 4, "PostgreSQL Oid width");
_Static_assert(sizeof(unsigned long) == 4, "OpenSSL version width");
_Static_assert(sizeof(JadrenPgFarproc) == 8, "Windows FARPROC width");

/* Compile-only private harness mapping; never a release environment switch. */
#if defined(JADREN_POSTGRES_TEST_WINDOWS)
#define PG_OS(name) jadren_pg_test_##name
#define PG_IMPORT
#else
#define PG_OS(name) name
#define PG_IMPORT __declspec(dllimport)
#endif
PG_IMPORT JadrenPgModule __stdcall PG_OS(GetModuleHandleW)(const JadrenPgWchar *);
PG_IMPORT JadrenPgDword __stdcall PG_OS(GetModuleFileNameW)(JadrenPgModule, JadrenPgWchar *, JadrenPgDword);
PG_IMPORT JadrenPgFarproc __stdcall PG_OS(GetProcAddress)(JadrenPgModule, const char *);
PG_IMPORT JadrenPgModule __stdcall PG_OS(LoadLibraryExW)(const JadrenPgWchar *, void *, JadrenPgDword);
PG_IMPORT JadrenPgDword __stdcall PG_OS(GetFileAttributesW)(const JadrenPgWchar *);
PG_IMPORT JadrenPgDword __stdcall PG_OS(GetLastError)(void);
PG_IMPORT JadrenPgWchar *__stdcall PG_OS(GetEnvironmentStringsW)(void);
PG_IMPORT JadrenPgBool __stdcall PG_OS(FreeEnvironmentStringsW)(JadrenPgWchar *);
PG_IMPORT unsigned long long __stdcall PG_OS(GetTickCount64)(void);

typedef struct JadrenPgSlot {
    uint64_t generation;
    JadrenPgConn *connection;
    uint64_t deadline;
    uint64_t affected;
    uint32_t rows;
    int poll_status;
    int txstate;
    uint8_t state;
    uint8_t operation;
    uint8_t commit_attempt;
    uint8_t flush_pending;
    uint8_t terminal;
    uint8_t sql_error;
    uint8_t server_error;
    uint8_t logical_error;
    uint8_t tag_valid;
    uint8_t abort_tag;
    uint8_t sqlstate[5];
    uint8_t scratch[PG_SCRATCH_CAP];
} JadrenPgSlot;

static JadrenPgSlot pg_slots[PG_SLOT_COUNT];
static volatile uint32_t pg_guard;
static uint8_t pg_loader_state;
static JadrenPgModule pg_modules[6];
static JadrenPgWchar pg_bundle[512];
static uint32_t pg_bundle_units;
static JadrenPgWchar pg_requested[512];
static JadrenPgWchar pg_observed[512];
static uint8_t pg_config_scratch[4096];
static uint8_t pg_sql_scratch[4097];

static JadrenPgConnectStartFn pg_connect_start;
static JadrenPgConnectPollFn pg_connect_poll;
static JadrenPgStatusFn pg_status;
static JadrenPgSocketFn pg_socket;
static JadrenPgSocketPollFn pg_socket_poll;
static JadrenPgNonblockingFn pg_set_nonblocking;
static JadrenPgIsNonblockingFn pg_is_nonblocking;
static JadrenPgNoticeSetterFn pg_set_notice;
static JadrenPgFinishFn pg_finish;
static JadrenPgSendFn pg_send;
static JadrenPgConnStepFn pg_single_row;
static JadrenPgConnStepFn pg_flush;
static JadrenPgConnStepFn pg_consume;
static JadrenPgConnStepFn pg_busy;
static JadrenPgGetResultFn pg_get_result;
static JadrenPgResultStatusFn pg_result_status;
static JadrenPgResultCountFn pg_ntuples;
static JadrenPgResultCountFn pg_nfields;
static JadrenPgFieldFormatFn pg_fformat;
static JadrenPgFieldTypeFn pg_ftype;
static JadrenPgFieldIntFn pg_getlength;
static JadrenPgFieldIntFn pg_getisnull;
static JadrenPgFieldValueFn pg_getvalue;
static JadrenPgResultTextFn pg_command_tag;
static JadrenPgResultTextFn pg_command_rows;
static JadrenPgErrorFieldFn pg_error_field;
static JadrenPgClearFn pg_clear;
static JadrenPgTransactionStatusFn pg_transaction_status;
static JadrenPgVersionFn pg_library_version;
static JadrenPgSslInitFn pg_ssl_init;
static JadrenPgSslVersionFn pg_ssl_version;

static int pg_lock(void) {
    uint32_t expected = 0;
    return __atomic_compare_exchange_n(&pg_guard, &expected, 1, 0,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}
static void pg_unlock(void) {
    __atomic_store_n(&pg_guard, 0, __ATOMIC_RELEASE);
}
static uint16_t pg_fold(uint16_t value) {
    return value >= 'A' && value <= 'Z' ? (uint16_t)(value + ('a' - 'A')) : value;
}
static int pg_wide_equal(const JadrenPgWchar *left, const JadrenPgWchar *right,
                         uint32_t length) {
    uint32_t index;
    for (index = 0; index < length; ++index)
        if (pg_fold((uint16_t)left[index]) != pg_fold((uint16_t)right[index])) return 0;
    return left[length] == 0 && right[length] == 0;
}
static int pg_environment_key(const JadrenPgWchar *key, uint32_t length,
                              const char *literal, int exact) {
    uint32_t index = 0;
    while (literal[index] != 0) {
        if (index >= length || pg_fold((uint16_t)key[index]) !=
                               pg_fold((uint16_t)(uint8_t)literal[index])) return 0;
        ++index;
    }
    return !exact || index == length;
}
static int pg_environment(void) {
    JadrenPgWchar *block = PG_OS(GetEnvironmentStringsW)();
    uint32_t cursor = 0;
    int accepted = 0;
    if (block == NULL) return 0;
    while (cursor < 65536) {
        uint32_t begin = cursor, key_length = UINT32_MAX;
        if (block[cursor] == 0) { accepted = 1; break; }
        while (cursor < 65536 && block[cursor] != 0) {
            if (block[cursor] == '=' && key_length == UINT32_MAX) key_length = cursor - begin;
            ++cursor;
        }
        if (cursor == 65536 || key_length == UINT32_MAX) break;
        if (pg_environment_key(block + begin, key_length, "PG", 0) ||
            pg_environment_key(block + begin, key_length, "OPENSSL", 0) ||
            pg_environment_key(block + begin, key_length, "SSL_CERT", 0) ||
            pg_environment_key(block + begin, key_length, "SSLKEYLOGFILE", 1) ||
            pg_environment_key(block + begin, key_length, "RANDFILE", 1)) break;
        ++cursor;
    }
    if (!PG_OS(FreeEnvironmentStringsW)(block)) accepted = 0;
    return accepted;
}
static int pg_placeholder(const JadrenPgConfig *config) {
    uint32_t units;
    JadrenPgDword attributes, error;
    if (!pg_path(config->fields[7], config->lengths[7],
                  (uint16_t *)pg_requested, &units)) return 0;
    attributes = PG_OS(GetFileAttributesW)(pg_requested);
    if (attributes != UINT32_MAX) return 0;
    error = PG_OS(GetLastError)();
    return error == 2 || error == 3;
}
static int pg_provenance(JadrenPgModule module, uint32_t units) {
    uint32_t index;
    JadrenPgDword actual;
    for (index = 0; index < 512; ++index) pg_observed[index] = (JadrenPgWchar)0xffff;
    actual = PG_OS(GetModuleFileNameW)(module, pg_observed, 512);
    return actual != 0 && actual < 512 && actual == units &&
           pg_wide_equal(pg_observed, pg_requested, units);
}

#define PG_RESOLVE(destination, type, module_index, spelling) \
    do { \
        destination = (type)(void *)PG_OS(GetProcAddress)(pg_modules[module_index], spelling); \
        if (destination == NULL) return 0; \
    } while (0)

static int pg_load(const JadrenPgConfig *config) {
    static const JadrenPgWchar *const names[6] = {
        L"libwinpthread-1.dll", L"libiconv-2.dll", L"libintl-9.dll",
        L"libcrypto-3-x64.dll", L"libssl-3-x64.dll", L"libpq.dll"
    };
    uint32_t index, cursor, part, units;
    if (pg_loader_state == 2) return 0;
    if (!pg_path(config->fields[0], config->lengths[0],
                  (uint16_t *)pg_requested, &units)) return 0;
    if (pg_loader_state == 1)
        return units == pg_bundle_units && pg_wide_equal(pg_bundle, pg_requested, units);
    pg_loader_state = 2;
    for (index = 0; index < 6; ++index)
        if (PG_OS(GetModuleHandleW)(names[index]) != NULL) return 0;
    pg_bundle_units = units;
    for (index = 0; index <= units; ++index) pg_bundle[index] = pg_requested[index];
    for (index = 0; index < 6; ++index) {
        cursor = pg_bundle_units;
        for (part = 0; part < cursor; ++part) pg_requested[part] = pg_bundle[part];
        if (cursor == 0 || pg_requested[cursor - 1] != '\\') {
            if (cursor >= 511) return 0;
            pg_requested[cursor++] = '\\';
        }
        for (part = 0; names[index][part] != 0; ++part) {
            if (cursor >= 511) return 0;
            pg_requested[cursor++] = names[index][part];
        }
        pg_requested[cursor] = 0;
        pg_modules[index] = PG_OS(LoadLibraryExW)(pg_requested, NULL, 0x00000900UL);
        if (pg_modules[index] == NULL || !pg_provenance(pg_modules[index], cursor)) return 0;
    }
    /* First OpenSSL API, before version query or any libpq connection call. */
    PG_RESOLVE(pg_ssl_init, JadrenPgSslInitFn, 4, "OPENSSL_init_ssl");
    if (pg_ssl_init(UINT64_C(0x80), NULL) != 1) return 0;
    PG_RESOLVE(pg_ssl_version, JadrenPgSslVersionFn, 3, "OpenSSL_version_num");
    if (pg_ssl_version() != 0x30500090UL) return 0;
    PG_RESOLVE(pg_library_version, JadrenPgVersionFn, 5, "PQlibVersion");
    if (pg_library_version() != 180006) return 0;
    PG_RESOLVE(pg_connect_start, JadrenPgConnectStartFn, 5, "PQconnectStartParams");
    PG_RESOLVE(pg_connect_poll, JadrenPgConnectPollFn, 5, "PQconnectPoll");
    PG_RESOLVE(pg_status, JadrenPgStatusFn, 5, "PQstatus");
    PG_RESOLVE(pg_socket, JadrenPgSocketFn, 5, "PQsocket");
    PG_RESOLVE(pg_socket_poll, JadrenPgSocketPollFn, 5, "PQsocketPoll");
    PG_RESOLVE(pg_set_nonblocking, JadrenPgNonblockingFn, 5, "PQsetnonblocking");
    PG_RESOLVE(pg_is_nonblocking, JadrenPgIsNonblockingFn, 5, "PQisnonblocking");
    PG_RESOLVE(pg_set_notice, JadrenPgNoticeSetterFn, 5, "PQsetNoticeReceiver");
    PG_RESOLVE(pg_finish, JadrenPgFinishFn, 5, "PQfinish");
    PG_RESOLVE(pg_send, JadrenPgSendFn, 5, "PQsendQueryParams");
    PG_RESOLVE(pg_single_row, JadrenPgConnStepFn, 5, "PQsetSingleRowMode");
    PG_RESOLVE(pg_flush, JadrenPgConnStepFn, 5, "PQflush");
    PG_RESOLVE(pg_consume, JadrenPgConnStepFn, 5, "PQconsumeInput");
    PG_RESOLVE(pg_busy, JadrenPgConnStepFn, 5, "PQisBusy");
    PG_RESOLVE(pg_get_result, JadrenPgGetResultFn, 5, "PQgetResult");
    PG_RESOLVE(pg_result_status, JadrenPgResultStatusFn, 5, "PQresultStatus");
    PG_RESOLVE(pg_ntuples, JadrenPgResultCountFn, 5, "PQntuples");
    PG_RESOLVE(pg_nfields, JadrenPgResultCountFn, 5, "PQnfields");
    PG_RESOLVE(pg_fformat, JadrenPgFieldFormatFn, 5, "PQfformat");
    PG_RESOLVE(pg_ftype, JadrenPgFieldTypeFn, 5, "PQftype");
    PG_RESOLVE(pg_getlength, JadrenPgFieldIntFn, 5, "PQgetlength");
    PG_RESOLVE(pg_getisnull, JadrenPgFieldIntFn, 5, "PQgetisnull");
    PG_RESOLVE(pg_getvalue, JadrenPgFieldValueFn, 5, "PQgetvalue");
    PG_RESOLVE(pg_command_tag, JadrenPgResultTextFn, 5, "PQcmdStatus");
    PG_RESOLVE(pg_command_rows, JadrenPgResultTextFn, 5, "PQcmdTuples");
    PG_RESOLVE(pg_error_field, JadrenPgErrorFieldFn, 5, "PQresultErrorField");
    PG_RESOLVE(pg_clear, JadrenPgClearFn, 5, "PQclear");
    PG_RESOLVE(pg_transaction_status, JadrenPgTransactionStatusFn, 5, "PQtransactionStatus");
    pg_loader_state = 1;
    return 1;
}
#undef PG_RESOLVE

static void pg_notice(void *argument, const JadrenPgResult *result) {
    (void)argument;
    (void)result;
}
static JadrenPgSlot *pg_reserve(uint32_t *index_output) {
    uint32_t index;
    for (index = 0; index < PG_SLOT_COUNT; ++index) {
        JadrenPgSlot *slot = pg_slots + index;
        if (slot->state == 0 && slot->generation < PG_MAX_GENERATION) {
            ++slot->generation;
            slot->state = 1;
            slot->connection = NULL;
            slot->txstate = 4;
            slot->operation = 0;
            slot->commit_attempt = 0;
            slot->logical_error = 0;
            slot->rows = 0;
            slot->affected = 0;
            pg_wipe(slot->sqlstate, 5);
            *index_output = index;
            return slot;
        }
    }
    return NULL;
}
static JadrenPgSlot *pg_lookup(uint64_t handle) {
    uint32_t index = (uint32_t)(handle & 255);
    uint64_t generation = handle >> 8;
    JadrenPgSlot *slot;
    if (index == 0 || index > PG_SLOT_COUNT || generation == 0) return NULL;
    slot = pg_slots + index - 1;
    if (slot->state == 0 || slot->generation != generation || slot->connection == NULL)
        return NULL;
    return slot;
}
static void pg_close_slot(JadrenPgSlot *slot) {
    JadrenPgConn *connection = slot->connection;
    slot->connection = NULL;
    slot->state = 0;
    slot->operation = 0;
    slot->commit_attempt = 0;
    slot->logical_error = 0;
    slot->txstate = 4;
    if (connection != NULL) pg_finish(connection);
    pg_wipe(slot->scratch, PG_SCRATCH_CAP);
    pg_wipe(slot->sqlstate, 5);
}
static int pg_deadline(JadrenPgSlot *slot, uint32_t timeout) {
    uint64_t now = PG_OS(GetTickCount64)();
    if (now > UINT64_MAX - timeout) return 0;
    slot->deadline = now + timeout;
    return 1;
}
static int pg_expired(const JadrenPgSlot *slot) {
    return (uint64_t)PG_OS(GetTickCount64)() >= slot->deadline;
}
static int pg_text_equal(const char *text, const char *literal) {
    uint32_t index = 0;
    if (text == NULL) return 0;
    while (literal[index] != 0) {
        if (text[index] != literal[index]) return 0;
        ++index;
    }
    return text[index] == 0;
}
static void pg_meta(uint8_t output[32], const JadrenPgSlot *slot,
                    uint8_t outcome, uint32_t row_length, int txstate) {
    pg_wipe(output, 32);
    output[0] = 'P'; output[1] = 'G'; output[2] = 'M'; output[3] = '1';
    output[4] = (uint8_t)txstate;
    output[5] = slot->operation;
    output[6] = outcome;
    pg_write32(output + 8, row_length);
    pg_write32(output + 12, slot->rows);
    pg_write64(output + 16, slot->affected);
    pg_copy(output + 24, slot->sqlstate, 5);
}
static int32_t pg_poll_failure(JadrenPgSlot *slot, int32_t status,
                                uint8_t outcome, uint8_t *meta) {
    uint8_t staged[32];
    if (slot->commit_attempt) status = -6;
    pg_meta(staged, slot, outcome, 0, 4);
    pg_close_slot(slot);
    pg_copy(meta, staged, 32);
    pg_wipe(staged, 32);
    return status;
}
static void pg_reset_operation(JadrenPgSlot *slot, uint8_t operation) {
    slot->operation = operation;
    slot->rows = 0;
    slot->affected = 0;
    slot->terminal = 0;
    slot->sql_error = 0;
    slot->server_error = 0;
    slot->tag_valid = 0;
    slot->abort_tag = 0;
    slot->flush_pending = 1;
    pg_wipe(slot->sqlstate, 5);
}
static int32_t pg_send_operation(JadrenPgSlot *slot, const char *sql,
                                  const JadrenPgParams *params,
                                  uint8_t operation, uint32_t timeout) {
    const char *values[16];
    uint64_t position = 0;
    uint32_t index;
    int32_t status = 0;
    if (!pg_deadline(slot, timeout)) { pg_close_slot(slot); return -5; }
    for (index = 0; index < params->count; ++index) {
        if (params->nulls[index]) values[index] = NULL;
        else if (params->formats[index] == 1) values[index] = (const char *)params->values[index];
        else {
            uint64_t length = (uint64_t)params->lengths[index];
            if (position > PG_SCRATCH_CAP || length + 1 > PG_SCRATCH_CAP - position) {
                pg_wipe(slot->scratch, PG_SCRATCH_CAP);
                return -10;
            }
            values[index] = (const char *)(slot->scratch + position);
            pg_copy(slot->scratch + position, params->values[index], length);
            slot->scratch[position + length] = 0;
            position += length + 1;
        }
    }
    pg_reset_operation(slot, operation);
    slot->commit_attempt = operation == 4;
    slot->state = 3;
    if (pg_send(slot->connection, sql, params->count, params->types, values,
                 params->lengths, params->formats, 1) != 1 ||
        pg_single_row(slot->connection) != 1) {
        status = slot->commit_attempt ? -6 : -3;
        pg_close_slot(slot);
    }
    pg_wipe(slot->scratch, PG_SCRATCH_CAP);
    return status;
}
static int pg_rows_count(const char *text, uint64_t *value_output) {
    uint64_t value = 0;
    uint32_t index;
    if (text == NULL) return 0;
    for (index = 0; index <= 20; ++index) {
        uint8_t byte = (uint8_t)text[index];
        uint32_t digit;
        if (byte == 0) { *value_output = value; return 1; }
        if (index == 20 || byte < '0' || byte > '9') return 0;
        digit = byte - '0';
        if (value > (UINT64_MAX - digit) / 10) return 0;
        value = value * 10 + digit;
    }
    return 0;
}
static int pg_sqlstate(JadrenPgSlot *slot, const JadrenPgResult *result) {
    const char *text = pg_error_field(result, 'C');
    uint32_t index;
    if (text == NULL) return 0;
    for (index = 0; index < 5; ++index) {
        uint8_t next = (uint8_t)text[index];
        if (!((next >= 'A' && next <= 'Z') || (next >= '0' && next <= '9'))) {
            pg_wipe(slot->sqlstate, 5);
            return 0;
        }
        slot->sqlstate[index] = next;
    }
    if (text[5] != 0) { pg_wipe(slot->sqlstate, 5); return 0; }
    return 1;
}
static int pg_pack_row(JadrenPgSlot *slot, const JadrenPgResult *result,
                       uint64_t capacity, uint32_t *packed_output) {
    int columns = pg_nfields(result), column;
    uint64_t position = 2;
    if (columns < 0 || columns > 16 || pg_ntuples(result) != 1 || slot->rows >= 1024)
        return 0;
    pg_write16(slot->scratch, (uint16_t)columns);
    for (column = 0; column < columns; ++column) {
        int is_null = pg_getisnull(result, 0, column);
        int size = pg_getlength(result, 0, column);
        const char *value;
        if ((is_null != 0 && is_null != 1) || size < 0 || (is_null && size != 0) ||
            pg_fformat(result, column) != 1 || position > PG_SCRATCH_CAP ||
            (uint64_t)size + 10 > PG_SCRATCH_CAP - position) return 0;
        pg_write32(slot->scratch + position, pg_ftype(result, column));
        slot->scratch[position + 4] = 1;
        slot->scratch[position + 5] = (uint8_t)is_null;
        pg_write32(slot->scratch + position + 6, (uint32_t)size);
        position += 10;
        value = pg_getvalue(result, 0, column);
        if (size != 0 && value == NULL) return 0;
        pg_copy(slot->scratch + position, (const uint8_t *)value, (uint64_t)size);
        position += (uint64_t)size;
    }
    if (position > capacity) return 0;
    *packed_output = (uint32_t)position;
    return 1;
}
static int32_t pg_complete(JadrenPgSlot *slot, uint8_t *meta) {
    uint8_t staged[32], outcome = 1;
    int txstate = pg_transaction_status(slot->connection);
    int32_t status = 0;
    if (pg_status(slot->connection) != 0 ||
        (txstate != 0 && txstate != 2 && txstate != 3) || !slot->terminal)
        return pg_poll_failure(slot, -3, 4, meta);
    if (slot->sql_error) {
        if (!slot->server_error ||
            (slot->operation == 3 ? txstate != 3 : (txstate != 0 && txstate != 3)))
            return pg_poll_failure(slot, -3, 8, meta);
        status = -3;
        outcome = 3;
    } else {
        if (!slot->tag_valid ||
            (slot->operation == 2 && txstate != 2) ||
            (slot->operation == 3 && txstate != 2) ||
            (slot->operation == 4 && txstate != 0) ||
            (slot->operation == 5 && txstate != 0))
            return pg_poll_failure(slot, -3, 8, meta);
        if (slot->abort_tag) { status = -8; outcome = 7; }
    }
    pg_meta(staged, slot, outcome, 0, txstate);
    slot->state = 2;
    slot->txstate = txstate;
    slot->logical_error = txstate == 3;
    slot->commit_attempt = 0;
    slot->operation = 0;
    pg_wipe(slot->scratch, PG_SCRATCH_CAP);
    pg_copy(meta, staged, 32);
    pg_wipe(staged, 32);
    return status;
}
#endif

int32_t postgres_connect_start_exact(const uint8_t *input, uint64_t input_length,
                                      uint32_t timeout, uint8_t *output,
                                      uint64_t output_length) {
    JadrenPgConfig config;
    int32_t status;
    if (timeout == 0 || timeout > 30000 || output_length != 8 ||
        !pg_range(output, output_length) || !pg_range(input, input_length) ||
        pg_overlap(input, input_length, output, output_length)) return -1;
    status = pg_config(input, input_length, &config);
    if (status != 0) return status;
#if defined(_WIN32) && !defined(JADREN_POSTGRES_TEST_UNSUPPORTED)
    {
        static const char *const keys[25] = {
            "hostaddr", "host", "port", "dbname", "user", "password", "sslmode",
            "channel_binding", "gssencmode", "sslcertmode", "require_auth",
            "application_name", "client_encoding", "sslcert", "sslkey", "sslcrl",
            "sslrootcert", "ssl_min_protocol_version", "sslnegotiation", "sslcompression",
            "sslsni", NULL, NULL, NULL, NULL
        };
        const char *values[25], *fields[8];
        char port[6];
        uint32_t position = 0, index, slot_index = 0, digits = 0, number;
        JadrenPgSlot *slot;
        if (!pg_lock()) return -4;
        if (!pg_environment() || !pg_placeholder(&config)) { pg_unlock(); return -12; }
        if (!pg_load(&config)) { pg_unlock(); return -11; }
        slot = pg_reserve(&slot_index);
        if (slot == NULL) { pg_unlock(); return -10; }
        if (!pg_deadline(slot, timeout)) { pg_close_slot(slot); pg_unlock(); return -5; }
        for (index = 0; index < 8; ++index) {
            uint32_t length = config.lengths[index];
            if (length + 1 > sizeof(pg_config_scratch) - position) { status = -10; break; }
            fields[index] = (const char *)(pg_config_scratch + position);
            pg_copy(pg_config_scratch + position, config.fields[index], length);
            pg_config_scratch[position + length] = 0;
            position += length + 1;
        }
        if (status == 0) {
            number = config.port;
            do { port[digits++] = (char)('0' + number % 10); number /= 10; } while (number);
            for (index = 0; index < digits / 2; ++index) {
                char temp = port[index];
                port[index] = port[digits - index - 1];
                port[digits - index - 1] = temp;
            }
            port[digits] = 0;
            values[0] = fields[1]; values[1] = fields[2]; values[2] = port;
            values[3] = fields[3]; values[4] = fields[4]; values[5] = fields[5];
            values[6] = config.mode == 0 ? "disable" : "verify-full";
            values[7] = config.mode == 0 ? "disable" : "require";
            values[8] = "disable"; values[9] = "disable";
            values[10] = "scram-sha-256"; values[11] = "jadren_postgres_native";
            values[12] = "UTF8"; values[13] = fields[7]; values[14] = fields[7];
            values[15] = fields[7]; values[16] = config.mode == 0 ? fields[7] : fields[6];
            values[17] = "TLSv1.2"; values[18] = "postgres"; values[19] = "0";
            values[20] = "1";
            for (index = 21; index < 25; ++index) values[index] = NULL;
            slot->connection = pg_connect_start(keys, values, 0);
            if (slot->connection == NULL) status = -10;
            else {
                (void)pg_set_notice(slot->connection, pg_notice, NULL);
                if (pg_status(slot->connection) == 1) status = -3;
            }
        }
        pg_wipe(pg_config_scratch, sizeof(pg_config_scratch));
        pg_wipe((uint8_t *)port, sizeof(port));
        if (status != 0) pg_close_slot(slot);
        else if (pg_expired(slot)) { pg_close_slot(slot); status = -5; }
        else {
            slot->poll_status = 2;
            pg_write64(output, (slot->generation << 8) | (slot_index + 1));
        }
        pg_unlock();
        return status;
    }
#else
    return -11;
#endif
}

int32_t postgres_connect_poll(uint64_t handle) {
#if defined(_WIN32) && !defined(JADREN_POSTGRES_TEST_UNSUPPORTED)
    JadrenPgSlot *slot;
    int socket, ready, polled;
    int32_t status = 1;
    if (!pg_lock()) return -4;
    slot = pg_lookup(handle);
    if (slot == NULL) { pg_unlock(); return -2; }
    if (slot->state != 1) { pg_unlock(); return -9; }
    if (pg_expired(slot)) { pg_close_slot(slot); pg_unlock(); return -5; }
    socket = pg_socket(slot->connection);
    if (socket < 0 || (slot->poll_status != 1 && slot->poll_status != 2)) {
        pg_close_slot(slot); pg_unlock(); return -3;
    }
    ready = pg_socket_poll(socket, slot->poll_status == 1, slot->poll_status == 2, 0);
    if (ready < 0) { pg_close_slot(slot); status = -3; }
    else if (ready != 0) {
        polled = pg_connect_poll(slot->connection);
        if (polled == 1 || polled == 2) slot->poll_status = polled;
        else if (polled == 3 && pg_status(slot->connection) == 0 &&
                 pg_set_nonblocking(slot->connection, 1) == 0 &&
                 pg_is_nonblocking(slot->connection) == 1 &&
                 pg_transaction_status(slot->connection) == 0) {
            slot->state = 2; slot->txstate = 0; status = 0;
        } else { pg_close_slot(slot); status = -3; }
    }
    if (status >= 0 && pg_expired(slot)) { pg_close_slot(slot); status = -5; }
    pg_unlock();
    return status;
#else
    (void)handle;
    return -11;
#endif
}

int32_t postgres_query_start_exact(uint64_t handle, const uint8_t *sql,
                                    uint64_t sql_length, const uint8_t *pack,
                                    uint64_t pack_length, uint32_t timeout) {
    JadrenPgParams params;
    if (timeout == 0 || timeout > 30000 || sql_length == 0 || sql_length > 4096 ||
        !pg_range(sql, sql_length) || !pg_utf8(sql, sql_length) ||
        !pg_params(pack, pack_length, &params)) return -1;
#if defined(_WIN32) && !defined(JADREN_POSTGRES_TEST_UNSUPPORTED)
    {
        JadrenPgSlot *slot;
        int32_t status;
        if (!pg_lock()) return -4;
        slot = pg_lookup(handle);
        if (slot == NULL) { pg_unlock(); return -2; }
        if (slot->state != 2 || slot->txstate != 2 || slot->logical_error) {
            pg_unlock(); return -9;
        }
        pg_copy(pg_sql_scratch, sql, sql_length);
        pg_sql_scratch[sql_length] = 0;
        status = pg_send_operation(slot, (const char *)pg_sql_scratch, &params, 3, timeout);
        pg_wipe(pg_sql_scratch, sizeof(pg_sql_scratch));
        pg_unlock();
        return status;
    }
#else
    (void)handle;
    return -11;
#endif
}

int32_t postgres_transaction_start(uint64_t handle, uint8_t action, uint32_t timeout) {
    if (timeout == 0 || timeout > 30000) return -1;
    if (action > 2) return -9;
#if defined(_WIN32) && !defined(JADREN_POSTGRES_TEST_UNSUPPORTED)
    {
        static const char *const commands[3] = {"BEGIN", "COMMIT", "ROLLBACK"};
        static const uint8_t operations[3] = {2, 4, 5};
        JadrenPgParams params;
        JadrenPgSlot *slot;
        int32_t status;
        if (!pg_lock()) return -4;
        slot = pg_lookup(handle);
        if (slot == NULL) { pg_unlock(); return -2; }
        if (slot->state != 2 ||
            (action == 0 && slot->txstate != 0) ||
            (action == 1 && (slot->txstate != 2 || slot->logical_error)) ||
            (action == 2 && slot->txstate != 2 && slot->txstate != 3)) {
            pg_unlock(); return -9;
        }
        params.count = 0;
        status = pg_send_operation(slot, commands[action], &params, operations[action], timeout);
        pg_unlock();
        return status;
    }
#else
    (void)handle;
    return -11;
#endif
}

int32_t postgres_query_poll_exact(uint64_t handle, uint8_t *row, uint64_t row_capacity,
                                   uint8_t *meta, uint64_t meta_length) {
    if (row_capacity == 0 || row_capacity > PG_SCRATCH_CAP || meta_length != 32 ||
        !pg_range(row, row_capacity) || !pg_range(meta, meta_length) ||
        pg_overlap(row, row_capacity, meta, meta_length)) return -1;
#if defined(_WIN32) && !defined(JADREN_POSTGRES_TEST_UNSUPPORTED)
    {
        JadrenPgSlot *slot;
        int32_t status = 1;
        uint32_t step;
        if (!pg_lock()) return -4;
        slot = pg_lookup(handle);
        if (slot == NULL) { pg_unlock(); return -2; }
        if (slot->state != 3) { pg_unlock(); return -9; }
        for (step = 0; step < 16; ++step) {
            int socket, ready, busy, result_status;
            JadrenPgResult *result;
            if (pg_expired(slot)) { status = pg_poll_failure(slot, -5, 5, meta); break; }
            if (pg_status(slot->connection) != 0 || (socket = pg_socket(slot->connection)) < 0) {
                status = pg_poll_failure(slot, -3, 4, meta); break;
            }
            if (slot->flush_pending) {
                int flushed = pg_flush(slot->connection);
                if (flushed < 0) { status = pg_poll_failure(slot, -3, 4, meta); break; }
                slot->flush_pending = flushed != 0;
                if (slot->flush_pending) {
                    ready = pg_socket_poll(socket, 1, 1, 0);
                    if (ready < 0) { status = pg_poll_failure(slot, -3, 4, meta); break; }
                    if (ready == 0) break;
                    ready = pg_socket_poll(socket, 1, 0, 0);
                    if (ready < 0 || (ready != 0 && pg_consume(slot->connection) != 1)) {
                        status = pg_poll_failure(slot, -3, 4, meta); break;
                    }
                    continue;
                }
            }
            busy = pg_busy(slot->connection);
            if (busy != 0 && busy != 1) { status = pg_poll_failure(slot, -3, 8, meta); break; }
            if (busy) {
                ready = pg_socket_poll(socket, 1, 0, 0);
                if (ready < 0) { status = pg_poll_failure(slot, -3, 4, meta); break; }
                if (ready == 0) break;
                if (pg_consume(slot->connection) != 1) {
                    status = pg_poll_failure(slot, -3, 4, meta); break;
                }
                if (pg_busy(slot->connection) != 0) continue;
            }
            result = pg_get_result(slot->connection);
            if (result == NULL) { status = pg_complete(slot, meta); break; }
            result_status = pg_result_status(result);
            if (result_status == 9) {
                uint8_t staged[32];
                uint32_t packed;
                if (slot->operation != 3 || slot->terminal ||
                    !pg_pack_row(slot, result, row_capacity, &packed)) {
                    pg_clear(result);
                    status = pg_poll_failure(slot, -7, 6, meta); break;
                }
                ++slot->rows;
                pg_meta(staged, slot, 2, packed, pg_transaction_status(slot->connection));
                pg_clear(result);
                pg_copy(row, slot->scratch, packed);
                pg_copy(meta, staged, 32);
                pg_wipe(staged, 32);
                pg_wipe(slot->scratch, PG_SCRATCH_CAP);
                status = 2;
                break;
            }
            if (result_status == 1 || result_status == 2) {
                const char *tag = pg_command_tag(result);
                int columns = pg_nfields(result);
                if (slot->terminal || pg_ntuples(result) != 0 || columns < 0 || columns > 16 ||
                    !pg_rows_count(pg_command_rows(result), &slot->affected)) {
                    pg_clear(result);
                    status = pg_poll_failure(slot, -7, 6, meta); break;
                }
                slot->terminal = 1;
                slot->tag_valid = slot->operation == 3;
                if (slot->operation == 2) slot->tag_valid = pg_text_equal(tag, "BEGIN");
                else if (slot->operation == 4) {
                    slot->tag_valid = pg_text_equal(tag, "COMMIT");
                    if (pg_text_equal(tag, "ROLLBACK")) { slot->tag_valid = 1; slot->abort_tag = 1; }
                } else if (slot->operation == 5) slot->tag_valid = pg_text_equal(tag, "ROLLBACK");
                pg_clear(result);
                continue;
            }
            if (result_status == 7 && !slot->terminal) {
                slot->terminal = 1;
                slot->sql_error = 1;
                slot->server_error = (uint8_t)pg_sqlstate(slot, result);
                pg_clear(result);
                continue;
            }
            pg_clear(result);
            status = pg_poll_failure(slot, -3, 8, meta);
            break;
        }
        pg_unlock();
        return status;
    }
#else
    (void)handle;
    return -11;
#endif
}

int32_t postgres_connection_close(uint64_t handle) {
#if defined(_WIN32) && !defined(JADREN_POSTGRES_TEST_UNSUPPORTED)
    JadrenPgSlot *slot;
    int32_t status;
    if (!pg_lock()) return -4;
    slot = pg_lookup(handle);
    if (slot == NULL) { pg_unlock(); return -2; }
    status = slot->commit_attempt ? -6 : 0;
    pg_close_slot(slot);
    pg_unlock();
    return status;
#else
    (void)handle;
    return -11;
#endif
}

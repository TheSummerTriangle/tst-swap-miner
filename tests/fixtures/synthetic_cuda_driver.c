// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic Linux libcuda stand-in for CPU-only launcher/host tests.
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define FAKE_EXPORT __declspec(dllexport)
#if defined(_MSC_VER)
#define strtok_r strtok_s
#endif
#else
#define FAKE_EXPORT
#endif

static int current_device = -1;
static int visible_devices[256];
static int visible_count = 0;
static int visible_initialized = 0;

static long long parse_ll(const char* value) {
    long long result = 0;
    int negative = 0;
    if (*value == '-') { negative = 1; ++value; }
    while (*value >= '0' && *value <= '9') {
        result = result * 10 + (*value - '0');
        ++value;
    }
    return negative ? -result : result;
}

static long long env_ll(const char* name, long long fallback) {
    const char* value = getenv(name);
    return value && *value ? parse_ll(value) : fallback;
}

static void format_uuid(int device, char* out, size_t size) {
    unsigned char b[16];
    memset(b, 0, sizeof(b));
    b[0] = 0x47; b[1] = 0x50; b[2] = 0x55; b[3] = (unsigned char)(device + 1);
    snprintf(out, size,
        "GPU-%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
        b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

static void ensure_visible(void) {
    if (visible_initialized) return;
    visible_initialized = 1;
    int base = (int)env_ll("FAKE_COUNT", 1);
    if (base < 0 || base > 256) base = 0;
    const char* text = getenv("CUDA_VISIBLE_DEVICES");
    if (!text) {
        for (int i = 0; i < base; ++i) visible_devices[visible_count++] = i;
        return;
    }
    if (!*text) return;
    char copy[4096];
    snprintf(copy, sizeof(copy), "%s", text);
    char* save = NULL;
    for (char* token = strtok_r(copy, ",", &save); token; token = strtok_r(NULL, ",", &save)) {
        while (*token == ' ' || *token == '\t') ++token;
        int phys = -1;
        if (*token >= '0' && *token <= '9') {
            char* end = NULL;
            long value = strtol(token, &end, 10);
            if (end && *end == '\0' && value >= 0 && value < base) phys = (int)value;
        } else {
            for (int i = 0; i < base; ++i) {
                char candidate[48];
                format_uuid(i, candidate, sizeof(candidate));
                if (strcmp(token, candidate) == 0) { phys = i; break; }
            }
        }
        if (phys < 0) continue;
        int duplicate = 0;
        for (int i = 0; i < visible_count; ++i)
            if (visible_devices[i] == phys) duplicate = 1;
        if (!duplicate && visible_count < 256) visible_devices[visible_count++] = phys;
    }
}

static long long env_ll_for(const char* pattern, int device, const char* base,
                            long long fallback) {
    char key[64];
    snprintf(key, sizeof(key), pattern, device);
    const char* value = getenv(key);
    if (value && *value) return parse_ll(value);
    return env_ll(base, fallback);
}

static int env_flag(const char* name) {
    const char* value = getenv(name);
    return value && *value && strcmp(value, "0") != 0;
}

static int env_flag_for(const char* pattern, int device, const char* base) {
    char key[64];
    snprintf(key, sizeof(key), pattern, device);
    return env_flag(key) || env_flag(base);
}

static size_t env_bytes(const char* name, size_t fallback_mib) {
    unsigned long long mib = (unsigned long long)env_ll(name, (long long)fallback_mib);
    return (size_t)(mib << 20);
}

static size_t env_bytes_for(const char* pattern, int device, const char* base,
                            size_t fallback_mib) {
    unsigned long long mib = (unsigned long long)env_ll_for(pattern, device, base,
                                                           (long long)fallback_mib);
    return (size_t)(mib << 20);
}

static void log_event(const char* event, int device) {
    const char* path = getenv("FAKE_CALL_LOG");
    if (!path || !*path) return;
    FILE* file = fopen(path, "a");
    if (!file) return;
    if (device >= 0) fprintf(file, "%s %d\n", event, device);
    else fprintf(file, "%s\n", event);
    fclose(file);
}

static int fail(void) { return env_flag("FAKE_FAIL"); }

FAKE_EXPORT int cuInit(unsigned flags) {
    (void)flags;
    log_event("init", -1);
    return fail();
}

#ifndef TST_FAKE_NO_DRIVER_VERSION
FAKE_EXPORT int cuDriverGetVersion(int* version) {
    if (fail() || env_flag("FAKE_VERSION_FAIL")) return 1;
    *version = (int)env_ll("FAKE_DRIVER_VERSION", 13050);
    return 0;
}
#endif

FAKE_EXPORT int cuDeviceGetCount(int* count) {
    if (fail() || env_flag("FAKE_COUNT_FAIL")) return 1;
    if (env_flag("FAKE_NEGATIVE_COUNT")) { *count = -1; return 0; }
    ensure_visible();
    *count = visible_count;
    return 0;
}

FAKE_EXPORT int cuDeviceGet(int* device, int ordinal) {
    if (fail() || env_flag("FAKE_DEVICE_GET_FAIL")) return 1;
    if (ordinal == (int)env_ll("FAKE_DEVICE_GET_FAIL_ORDINAL", -1)) return 1;
    ensure_visible();
    if (ordinal < 0 || ordinal >= visible_count) return 1;
    *device = visible_devices[ordinal];
    return 0;
}

FAKE_EXPORT int cuDevicePrimaryCtxRetain(void** context, int device) {
    if (fail() || env_flag("FAKE_RETAIN_FAIL") ||
        env_flag_for("FAKE_GPU%d_RETAIN_FAIL", device, "")) return 1;
    *context = (void*)(uintptr_t)(device + 1);
    log_event("retain", device);
    return 0;
}

FAKE_EXPORT int cuCtxSetCurrent(void* context) {
    if (fail() || env_flag("FAKE_CTX_FAIL")) return 1;
    current_device = context ? (int)(uintptr_t)context - 1 : -1;
    return 0;
}

#ifndef TST_FAKE_NO_CTX_GET_CURRENT
FAKE_EXPORT int cuCtxGetCurrent(void** context) {
    *context = NULL;
    return 0;
}
#endif

#ifndef NO_MEMINFO_V2
FAKE_EXPORT int cuMemGetInfo_v2(size_t* free_bytes, size_t* total_bytes) {
    const int device = current_device >= 0 ? current_device : 0;
    if (fail() || env_flag("FAKE_MEMINFO_FAIL") ||
        env_flag_for("FAKE_GPU%d_MEMINFO_FAIL", device, "")) return 1;
    size_t total = env_bytes_for("FAKE_GPU%d_TOTAL_MIB", device, "FAKE_TOTAL_MIB", 12288);
    if (env_flag("FAKE_CTX_TOTAL_ZERO") ||
        env_flag_for("FAKE_GPU%d_CTX_TOTAL_ZERO", device, "")) total = 0;
    size_t free = env_bytes_for("FAKE_GPU%d_FREE_MIB", device, "FAKE_FREE_MIB", 12000);
    if (env_flag("FAKE_FREE_GT_TOTAL") ||
        env_flag_for("FAKE_GPU%d_FREE_GT_TOTAL", device, ""))
        free = total + (size_t)(1024ULL << 20);
    *free_bytes = free;
    *total_bytes = total;
    log_event("meminfo", device);
    return 0;
}
#endif
#ifdef LEGACY_MEMINFO_ABI
FAKE_EXPORT int cuMemGetInfo(unsigned int* free_bytes, unsigned int* total_bytes) {
    if (free_bytes) *free_bytes = 1u << 30;
    if (total_bytes) *total_bytes = 1u << 30;
    return 0;
}
#endif

FAKE_EXPORT int cuDevicePrimaryCtxRelease(int device) {
    log_event("release", device);
    return fail() || env_flag("FAKE_RELEASE_FAIL") ||
        env_flag_for("FAKE_GPU%d_RELEASE_FAIL", device, "");
}

FAKE_EXPORT int cuGetErrorString(int result, const char** message) {
    if (message) *message = result ? "synthetic driver failure" : "success";
    return 0;
}

#ifndef TST_FAKE_NO_NAME
FAKE_EXPORT int cuDeviceGetName(char* name, int length, int device) {
    if (env_flag("FAKE_NAME_FAIL") ||
        env_flag_for("FAKE_GPU%d_NAME_FAIL", device, "")) return 1;
    char key[64];
    snprintf(key, sizeof(key), "FAKE_GPU%d_NAME", device);
    const char* chosen = getenv(key);
    if (!chosen || !*chosen) chosen = getenv("FAKE_NAME");
    if (length > 0) snprintf(name, (size_t)length, "%s",
                            chosen && *chosen ? chosen : "Synthetic RTX Sentinel");
    return 0;
}
#endif

#ifndef TST_FAKE_NO_PCI_BUS_ID
FAKE_EXPORT int cuDeviceGetPCIBusId(char* pci, int length, int device) {
    if (length > 0) snprintf(pci, (size_t)length, "0000:%02x:00.0", device + 1);
    return 0;
}
#endif

#ifndef TST_FAKE_NO_UUID
FAKE_EXPORT int cuDeviceGetUuid(unsigned char* uuid, int device) {
    if (!uuid) return 1;
    memset(uuid, 0, 16);
    uuid[0] = 0x47;
    uuid[1] = 0x50;
    uuid[2] = 0x55;
    uuid[3] = (unsigned char)(device + 1);
    return 0;
}
#endif

FAKE_EXPORT int cuDeviceGetAttribute(int* value, int attribute, int device) {
    if (env_flag("FAKE_ATTR_FAIL") ||
        env_flag_for("FAKE_GPU%d_ATTR_FAIL", device, "")) return 1;
    if (attribute == 75)
        *value = (int)env_ll_for("FAKE_GPU%d_CC_MAJOR", device, "FAKE_CC_MAJOR", 8);
    else if (attribute == 76)
        *value = (int)env_ll_for("FAKE_GPU%d_CC_MINOR", device, "FAKE_CC_MINOR", 6);
    else
        *value = 80;
    return 0;
}

FAKE_EXPORT int cuDeviceTotalMem_v2(size_t* bytes, int device) {
    if (fail() || env_flag("FAKE_TOTAL_FAIL") ||
        env_flag_for("FAKE_GPU%d_TOTAL_FAIL", device, "")) return 1;
    if (env_flag("FAKE_TOTAL_ZERO") ||
        env_flag_for("FAKE_GPU%d_TOTAL_ZERO", device, "")) {
        *bytes = 0;
        return 0;
    }
    *bytes = env_bytes_for("FAKE_GPU%d_TOTAL_MIB", device, "FAKE_TOTAL_MIB", 12288);
    return 0;
}

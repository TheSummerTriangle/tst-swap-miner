/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Test-only LD_PRELOAD fixture: answer the three /proc files that classify the
 * Linux NVIDIA driver stack from a directory chosen by the test, so the shipping
 * CLI sees the same simulated driver on every host. Production code is not
 * changed and has no override for these paths. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char* redirect(const char* path, char* buffer, size_t size) {
    static const char* const files[][2] = {
        {"/proc/sys/kernel/osrelease", "osrelease"},
        {"/proc/version", "version"},
        {"/proc/driver/nvidia/version", "driver_version"},
    };
    const char* root = getenv("TST_SIMULATED_PROC");
    if (!root || !path) return path;
    for (size_t i = 0; i < sizeof files / sizeof files[0]; ++i)
        if (strcmp(path, files[i][0]) == 0) {
            snprintf(buffer, size, "%s/%s", root, files[i][1]);
            return buffer;
        }
    return path;
}

#define REDIRECTED_OPEN(name)                                             \
    FILE* name(const char* path, const char* mode) {                      \
        static FILE* (*real)(const char*, const char*);                   \
        char buffer[PATH_MAX];                                            \
        if (!real) *(void**)(&real) = dlsym(RTLD_NEXT, #name);            \
        return real(redirect(path, buffer, sizeof buffer), mode);         \
    }
REDIRECTED_OPEN(fopen)
REDIRECTED_OPEN(fopen64)

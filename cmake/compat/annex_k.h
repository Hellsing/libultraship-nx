#pragma once

/*
 * C11 Annex K shim for newlib.
 *
 * libzip (fetched by libultraship) uses memcpy_s unconditionally; newlib on
 * Horizon does not implement Annex K. The call sites ignore the return value,
 * so a bounds-checked memcpy is sufficient and keeps the overflow check that
 * Annex K is used for.
 *
 * Force-included for the NintendoSwitch build tree by cmake/switch_compat.cmake.
 */

#include <stddef.h>
#include <string.h>
#include <errno.h>

static inline int memcpy_s(void* dst, size_t dstSize, const void* src, size_t count) {
    if (count > dstSize) {
        return 34; /* ERANGE */
    }
    if (count != 0) {
        memcpy(dst, src, count);
    }
    return 0;
}

static inline int strncpy_s(char* dst, size_t dstSize, const char* src, size_t count) {
    if (dstSize == 0) {
        return 34; /* ERANGE */
    }
    size_t n = 0;
    if (src != NULL) {
        while (n < count && (n + 1) < dstSize && src[n] != '\0') {
            dst[n] = src[n];
            ++n;
        }
    }
    dst[n] = '\0';
    return 0;
}

static inline size_t strerrorlen_s(int errnum) {
    const char* msg = strerror(errnum);
    return msg != NULL ? strlen(msg) : 0;
}

static inline int strerror_s(char* buf, size_t bufSize, int errnum) {
    const char* msg = strerror(errnum);
    if (msg == NULL) {
        msg = "unknown error";
    }
    if (bufSize == 0) {
        return 34; /* ERANGE */
    }
    size_t n = strlen(msg);
    if (n >= bufSize) {
        n = bufSize - 1;
    }
    memcpy(buf, msg, n);
    buf[n] = 0;
    return 0;
}

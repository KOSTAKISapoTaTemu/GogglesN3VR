/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * nvenc_api_ver.h — choose the NVENC API version the sender speaks to the driver.
 *
 * nvEncodeAPI.h (SDK 13.1) writes its own API version into every struct's
 * `version` field and into NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS.apiVersion. A
 * driver that only knows an older API answers nvEncOpenEncodeSessionEx with
 * NV_ENC_ERR_INVALID_VERSION (15). The R580 branch (582.xx), the last one for
 * Maxwell and Pascal GPUs (GTX 900/1000, Quadro M/P), stops at API 13.0.
 *
 * A struct's own revision number (bits 16..23 of `version`) changes whenever
 * its layout does. From SDK 12.2 through 13.1 every struct the sender passes
 * keeps the same revision, checked against the SDK 12.2, 13.0 and 13.1 headers:
 *   FUNCTION_LIST 2, OPEN_ENCODE_SESSION_EX 1, PRESET_CONFIG 5, CONFIG 9,
 *   INITIALIZE_PARAMS 7, RECONFIGURE_PARAMS 2, REGISTER_RESOURCE 5,
 *   CREATE_BITSTREAM_BUFFER 1, MAP_INPUT_RESOURCE 4, PIC_PARAMS 7,
 *   LOCK_BITSTREAM 2.
 * So the sender can use any API from 12.2 up to the header's by writing that
 * API into the version fields instead of the header's. SDK 12.0 and 12.1 used
 * older revisions with other layouts (CONFIG 8, INITIALIZE_PARAMS 5/6,
 * PIC_PARAMS 6, ...): a driver below 12.2 (before R550) is refused with a
 * message instead.
 *
 * Plain C so the host tests can build it with any compiler.
 */
#ifndef N3_NVENC_API_VER_H
#define N3_NVENC_API_VER_H

#include <stdint.h>

/* Oldest API whose struct layouts match the header's (see above). */
#define N3_NVENC_MIN_MAJOR 12u
#define N3_NVENC_MIN_MINOR 2u

/* The bits of a struct version that hold the API version (NVENCAPI_VERSION:
 * major in bits 0..15, minor in bits 24..27). The struct revision (16..23),
 * the 0x7 marker (28..30) and the bit-31 flag stay as the header has them. */
#define N3_NVENC_API_BITS 0x0F00FFFFu

#ifdef __cplusplus
#define N3_NVENC_FN static constexpr inline /* usable in static_assert */
#else
#define N3_NVENC_FN static inline
#endif

N3_NVENC_FN uint32_t n3_nvenc_api(uint32_t major, uint32_t minor)
{
    return major | (minor << 24);
}

/* `header_ver` (a *_VER macro of nvEncodeAPI.h) for API `api` instead of the header's. */
N3_NVENC_FN uint32_t n3_nvenc_restamp(uint32_t header_ver, uint32_t api)
{
    return (header_ver & ~N3_NVENC_API_BITS) | (api & N3_NVENC_API_BITS);
}

N3_NVENC_FN int n3_nvenc_older(uint32_t a_major, uint32_t a_minor, uint32_t b_major, uint32_t b_minor)
{
    return a_major < b_major || (a_major == b_major && a_minor < b_minor);
}

/*
 * Pick the API to use: the header's, or the driver's maximum when that is lower.
 * `driver_max` is what NvEncodeAPIGetMaxSupportedVersion returns:
 * (major << 4) | minor. Returns 1 with the chosen version in `major` and
 * `minor`, or 0 when the driver is older than N3_NVENC_MIN_MAJOR.N3_NVENC_MIN_MINOR
 * (then `major` and `minor` hold the driver's version, for the message).
 */
N3_NVENC_FN int n3_nvenc_pick(uint32_t driver_max, uint32_t built_major, uint32_t built_minor,
                                uint32_t* major, uint32_t* minor)
{
    const uint32_t d_major = driver_max >> 4;
    const uint32_t d_minor = driver_max & 0xFu;
    if (n3_nvenc_older(d_major, d_minor, N3_NVENC_MIN_MAJOR, N3_NVENC_MIN_MINOR)) {
        *major = d_major;
        *minor = d_minor;
        return 0;
    }
    if (n3_nvenc_older(d_major, d_minor, built_major, built_minor)) {
        *major = d_major;
        *minor = d_minor;
    } else {
        *major = built_major;
        *minor = built_minor;
    }
    return 1;
}

#endif /* N3_NVENC_API_VER_H */

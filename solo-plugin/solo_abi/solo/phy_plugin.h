/* Pure-C ABI for runtime-loadable and statically-linked Solo DataPhy extensions
 * (docs/how-to-build-a-plugin.md, docs/crc-mask-plugin-abi-issue.md).
 *
 * Design rules:
 * - Strict C11/C++20 compatible ABI: no C++ STL types, exceptions, RTTI, or vtables.
 * - Zero heap allocations on the 10 ms audio tick: all buffers cross as caller-owned
 *   pointer + length spans backed by preallocated scratch arenas.
 * - Identical vtable works both via startup-only dlopen (Pi 3B+, Linux, macOS) and via
 *   static linking on embedded targets (ESP32-S3 / esp32-tnc with SOLO_ENABLE_PLUGINS=OFF).
 * - ABI version remains 1u during prerelease; `struct_size` allows future additive
 *   trailing fields to be detected safely without breaking existing plugins.
 */
#ifndef SOLO_PHY_PLUGIN_H
#define SOLO_PHY_PLUGIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SOLO_PHY_ABI_VERSION 1u
#define SOLO_PHY_PLUGIN_ENTRY "solo_phy_register"

typedef struct SoloPhyModeDesc {
    uint16_t canonical_id;    /* phy_family(6) | mode_id(6) | codebook_rev(4) */
    uint8_t min_cap;          /* 0 = 500 Hz, 1 = 1200 Hz, 2 = 2400 Hz */
    uint8_t bulk_only;        /* 0 or 1 */
    uint16_t payload_bytes;   /* bytes per codeword */
    uint8_t max_cw;           /* max codewords per burst */
    uint8_t reserved;
    char name[24];            /* NUL-terminated human-readable mode name */
} SoloPhyModeDesc;

typedef struct SoloPhyCodebookDesc {
    uint8_t phy_family;
    uint8_t codebook_rev;
    uint16_t reserved;
    uint32_t codebook_hash;   /* digest over parity/constellation/sync tables */
} SoloPhyCodebookDesc;

typedef struct SoloPhyRxResult {
    int ready;                /* 1 if a burst completed on this poll, 0 otherwise */
    uint16_t canonical_id;
    int n_cw;
    int decoded_cw;
    double cfo_hz;
    double snr_db;
    double mer_db;
    double fade_db;
    double spread_hz;
    uint8_t* payload_out;     /* caller-owned flat output buffer */
    size_t payload_cap;
    size_t payload_len;
    double* tone_shares_out;  /* optional caller-owned flat [tone_rows * tone_cols], or NULL */
    size_t tone_shares_cap;   /* capacity in doubles */
    size_t tone_rows;         /* output: number of symbols written */
    size_t tone_cols;         /* output: tones per symbol (e.g. 4 for 4FSK, 2 for 2FSK) */
} SoloPhyRxResult;

typedef struct SoloPhyVTable {
    uint32_t abi_version;     /* MUST equal SOLO_PHY_ABI_VERSION (1u) */
    uint32_t struct_size;     /* MUST equal sizeof(SoloPhyVTable) */
    const char* plugin_name;  /* NUL-terminated static string */
    const char* version;      /* optional (nullable) semantic version string */
    const char* license;      /* optional (nullable) SPDX license identifier */

    /* Returns number of modes written to `out` (up to `max_out`). */
    size_t (*describe_modes)(SoloPhyModeDesc* out, size_t max_out);

    /* Returns number of codebook fingerprints written to `out` (up to `max_out`). */
    size_t (*describe_codebooks)(SoloPhyCodebookDesc* out, size_t max_out);

    /* Size in bytes of per-instance state buffer allocated once by host at startup. */
    size_t (*state_size)(void);

    /* Initialize / reset / optional teardown of instance state inside caller-owned `state`. */
    int (*init)(void* state, size_t state_bytes, int cap);
    void (*reset)(void* state);
    void (*destroy)(void* state);  /* nullable */

    /* Encode `payload[0..payload_len)` for `canonical_id` into `audio_out[0..audio_cap)`.
     * Returns samples written, or 0 on error / insufficient capacity. */
    size_t (*encode_burst)(void* state, uint16_t canonical_id,
                           const uint8_t* payload, size_t payload_len,
                           int cap, double* audio_out, size_t audio_cap);

    /* Feed 10 ms (80 samples @ 8 kHz) of RX audio into the plugin detector. */
    void (*feed_rx)(void* state, const double* rx_8k, size_t n_samples);

    /* Poll for a decoded burst. Returns 1 if `out->ready == 1`. */
    int (*poll_rx)(void* state, SoloPhyRxResult* out);

    /* Returns 1 if a preamble/burst is actively being tracked on RX. */
    int (*preamble_active)(const void* state);
} SoloPhyVTable;

/* Marks a plugin's entry function (solo_phy_register, solo_protocol_register, solo_voice_register) as exported
 * from its shared library. Linux and macOS export every function by default; Windows exports only those so
 * marked, and a DLL without it loads but has no entry symbol. */
#ifndef SOLO_PLUGIN_EXPORT
#if defined(_WIN32)
#define SOLO_PLUGIN_EXPORT __declspec(dllexport)
#elif defined(__GNUC__)
#define SOLO_PLUGIN_EXPORT __attribute__((visibility("default")))
#else
#define SOLO_PLUGIN_EXPORT
#endif
#endif

/* Signature of the exported plugin entry symbol `solo_phy_register`.
 * Returns pointer to a static SoloPhyVTable, or NULL on failure. */
typedef const SoloPhyVTable* (*SoloPhyRegisterFn)(uint32_t host_abi_version);

#ifdef __cplusplus
}
#endif

#endif /* SOLO_PHY_PLUGIN_H */

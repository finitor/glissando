/* Pure-C ABI for runtime-loadable and statically-linked Chameleon protocol plugins
 * (docs/chameleon-design.md, docs/plugin-ax25-implementation.md §4 Phase 3).
 *
 * Design rules:
 * - Strict C11/C++20 compatible ABI: no C++ STL types, exceptions, RTTI, or vtables.
 * - Zero heap allocations on the 10 ms audio tick: caller owns the state buffer.
 * - Protocol plugins may resolve loaded DataPhy plugins via host->lookup_phy(), read
 *   their validated MDL JSON manifest via host->mdl_json, and emit structured log
 *   messages via host->log().
 * - ABI version remains 1u during prerelease; `struct_size` allows future additive
 *   trailing fields to be detected safely without breaking existing plugins.
 */
#ifndef SOLO_PROTOCOL_PLUGIN_H
#define SOLO_PROTOCOL_PLUGIN_H

#include <stddef.h>
#include <stdint.h>

#include "solo/phy_plugin.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SOLO_PROTOCOL_ABI_VERSION 1u
#define SOLO_PROTOCOL_PLUGIN_ENTRY "solo_protocol_register"

/* Capability bitmask flags for SoloProtocolVTable::capabilities. */
#define SOLO_PROTO_CAP_ARQ           (1ULL << 0)  /* Connected ARQ sessions */
#define SOLO_PROTO_CAP_BROADCAST     (1ULL << 1)  /* Connectionless / KISS broadcast */
#define SOLO_PROTO_CAP_CONSTELLATION (1ULL << 2)  /* Emits eq_syms / tone_shares telemetry */
#define SOLO_PROTO_CAP_MULTI_BW      (1ULL << 3)  /* Supports multiple bandwidth caps */
#define SOLO_PROTO_CAP_CHAT          (1ULL << 4)  /* Interactive chat mode */
#define SOLO_PROTO_CAP_IDLE_PROBE    (1ULL << 5)  /* CRC-gated Chameleon idle watch */
#define SOLO_PROTO_CAP_PREVIEW       (1ULL << 6)  /* Live mid-burst constellation previews */
#define SOLO_PROTO_CAP_PING          (1ULL << 7)  /* Pings a station and answers pings; requires the `ping` table */
/* Sessions on this protocol are no place for files: too slow, or able to carry text only. The host's own clients
 * (the Chat tab's File button and drag and drop in solo-web, solo-app and the phone page) don't offer to send a file
 * over them, and GET /api/v1/protocol reports "no_file_transfer" so that other clients can do the same. It restricts
 * no one: a client on the data port may still write any bytes, and the plugin decides what to do with any it can't
 * send. Additive in ABI v1: a plugin without the bit keeps file transfer, as before. */
#define SOLO_PROTO_CAP_NO_FILE_TRANSFER (1ULL << 8)

/* Structured log severity levels passed to SoloProtocolHost::log(). */
enum SoloLogLevel {
    SOLO_LOG_DEBUG = 0,
    SOLO_LOG_INFO = 1,
    SOLO_LOG_WARNING = 2,
    SOLO_LOG_ERROR = 3
};

enum SoloProtocolSessionState {
    SOLO_PROTO_STATE_IDLE = 0,
    SOLO_PROTO_STATE_LISTEN = 1,
    SOLO_PROTO_STATE_CONNECTING = 2,
    SOLO_PROTO_STATE_CONNECTED = 3,
    SOLO_PROTO_STATE_DISCONNECTING = 4,
    SOLO_PROTO_STATE_CLOSED = 5
};

typedef struct SoloProtocolProbeResult {
    int crc_verified;        /* 1 iff a complete frame/header passed CRC/FCS verification */
    int addressed_to_me;     /* 1 iff the verified frame calls my_call or one of aliases */
    char peer_call[24];      /* NUL-terminated remote caller callsign if decoded */
} SoloProtocolProbeResult;

typedef struct SoloProtocolBurstInfo {
    char mode[32];            /* NUL-terminated submode name, e.g. "ardop-4fsk-500-100" */
    int n_cw;                 /* total codewords/frames in burst */
    int decoded;              /* decoded codewords */
    int failed;               /* failed codewords */
    int lost;                 /* 1 if burst was lost */
    int has_snr;              /* 1 if snr_db is valid */
    double snr_db;
    double cfo_hz;
    double* tone_shares_out;  /* optional caller-owned flat [tone_rows * tone_cols] */
    size_t tone_shares_cap;   /* capacity in doubles */
    size_t tone_rows;
    size_t tone_cols;
    float* eq_syms_out;       /* optional caller-owned interleaved [re, im] floats */
    size_t eq_syms_cap;       /* capacity in complex symbols (2 * eq_syms_cap floats) */
    size_t eq_syms_count;     /* output: number of complex IQ symbols written */
} SoloProtocolBurstInfo;

/* Caller-owned buffer for popping one received connectionless/KISS broadcast burst. */
typedef struct SoloProtocolHeardBurst {
    int has_key;              /* 1 if group key was decoded, 0 if MISSED */
    int key;                  /* group key when has_key == 1 */
    char call[24];            /* NUL-terminated sender callsign, or "" if absent */
    char submode[32];         /* NUL-terminated submode name */
    int n_cw;
    int lost;                 /* frames lost in burst */
    int has_snr;
    double snr_db;
    uint8_t* frame_data_out;  /* caller-owned contiguous buffer for concatenated frames */
    size_t frame_data_cap;
    size_t* frame_lens_out;   /* caller-owned array of per-frame byte lengths */
    size_t frame_lens_cap;
    size_t n_frames;          /* output: number of frames written */
} SoloProtocolHeardBurst;

/* Optional sub-table for plugins supporting connectionless / KISS broadcast (e.g. SoloEngine, AX.25 UI). */
typedef struct SoloProtocolBroadcastVTable {
    /* Map a group name (+ optional sender callsign) to an on-air key (>= 0), or < 0 on error. */
    int (*open_group)(void* state, const char* group, const char* from_call);
    void (*close_group)(void* state, int key);
    /* Max single-burst payload in bytes for `mode` (0 if unsupported). */
    size_t (*burst_capacity)(const void* state, const char* mode);
    /* Submit `n_frames` whole frames for `key` in `mode`. Returns burst_id >= 0, or < 0 on error. */
    int64_t (*submit)(void* state, int key, const char* mode,
                      const uint8_t* const* frames, const size_t* frame_lens,
                      size_t n_frames, int dup);
    /* Pop burst IDs that finished transmitting into `ids_out[0..cap)`. Returns count written. */
    size_t (*take_sent)(void* state, int64_t* ids_out, size_t cap);
    /* Pop one received broadcast burst into `out`. Returns 1 if popped, 0 if empty. */
    int (*take_heard)(void* state, SoloProtocolHeardBurst* out);
    /* Configure CSMA channel access parameters (KISS P persistence and SLOTTIME in seconds). */
    void (*set_access)(void* state, int persist, double slot_s);
} SoloProtocolBroadcastVTable;

/* How a ping ended, or that one was heard (SoloProtocolPingResult::outcome). */
enum SoloPingOutcome {
    SOLO_PING_ANSWERED = 0,      /* the station answered */
    SOLO_PING_NO_ANSWER = 1,     /* every try went unanswered */
    SOLO_PING_OLD_VERSION = 2,   /* it heard us, but runs a version without ping */
    SOLO_PING_BUSY = 3,          /* it heard us and is in a session */
    SOLO_PING_NOT_LISTENING = 4, /* it heard us and isn't accepting calls */
    SOLO_PING_ABORTED = 5,       /* ended here before an answer: abort(), connect(), or an incoming call */
    SOLO_PING_HEARD = 6          /* not a result of ours: `peer` pinged this station and is being answered */
};

/* One ping result. The host sets struct_size to its own sizeof before the call; a plugin writes no field that
 * ends past it, so fields can be added at the end. A plugin sets only the has_* flags of what it measured. */
typedef struct SoloProtocolPingResult {
    uint32_t struct_size;
    int outcome;             /* SoloPingOutcome */
    char peer[24];           /* NUL-terminated callsign of the other station */
    int tries;               /* pings sent, up to and including the one answered (0 for SOLO_PING_HEARD) */
    int has_snr_there;       /* 1 if snr_there_db is valid: how the other station heard us */
    double snr_there_db;     /* mean power in a 2500 Hz noise bandwidth */
    int snr_there_is_min;    /* 1 if the protocol could only say "at least" snr_there_db */
    int has_snr_here;        /* 1 if snr_here_db is valid: how we heard the other station */
    double snr_here_db;
    int has_offset;          /* 1 if offset_hz is valid: the other station's signal, above (+) or below ours */
    double offset_hz;
    int has_quality;         /* 1 if quality is valid: the protocol's own decode quality at the other station */
    int quality;             /* 0..100 */
} SoloProtocolPingResult;

/* Longest series one send() may ask for, and the longest a plugin may take to end one. */
#define SOLO_PING_MAX_TRIES 3
#define SOLO_PING_MAX_S 60

/* send() results. */
#define SOLO_PING_OK 0
#define SOLO_PING_ERR_BUSY (-1) /* a session, another ping or a transmission is under way */
#define SOLO_PING_ERR_CALL (-2) /* not a callsign this protocol can send */

/* Optional sub-table for plugins that can ping another station outside a session (SOLO_PROTO_CAP_PING).
 *
 * A ping is not a session: while one is under way, and while a heard one is answered, session_state() stays what it
 * was (LISTEN, IDLE or CLOSED), no event is emitted, and peer() is untouched.
 *
 * A heard ping to this station is answered only while the plugin is listening (listen(1), or activate_from_idle())
 * and answers are on, and at a bounded rate. Watched passively, probe_idle() reports such a ping like a call: it sets
 * addressed_to_me only if the plugin would answer it. The host then runs activate_from_idle(), where
 * session_state() must be LISTEN until the answer is out and IDLE after it, which hands the radio back. */
typedef struct SoloProtocolPingVTable {
    uint32_t struct_size;    /* sizeof(SoloProtocolPingVTable) */
    /* Ping `call` up to `tries` times (1..SOLO_PING_MAX_TRIES), stopping at the first answer. After SOLO_PING_OK
     * exactly one result other than SOLO_PING_HEARD follows, within SOLO_PING_MAX_S. */
    int (*send)(void* state, const char* call, int tries);
    /* Pop one result into `out`. Returns 1 if popped, 0 if empty. */
    int (*take_result)(void* state, SoloProtocolPingResult* out);
    /* Answer heard pings (1, the default) or stay silent (0). */
    void (*set_answer)(void* state, int on);
} SoloProtocolPingVTable;

/* Bitmask flags for SoloProtocolTxChunk::flags. */
#define SOLO_TX_CHUNK_OPEN  (1u << 0)  /* First chunk of a streamed burst (Step::tx_burst + tx_open) */
#define SOLO_TX_CHUNK_END   (1u << 1)  /* Final chunk of a streamed burst (Step::tx_more + tx_end) */
#define SOLO_TX_CHUNK_ABORT (1u << 2)  /* Abort current TX immediately (Step::tx_abort) */
#define SOLO_TX_CHUNK_PTT   (1u << 3)  /* Plugin transmitter PTT is currently active */

/* Caller-owned buffer for popping one look-ahead TX chunk or abort notice from a protocol plugin. */
typedef struct SoloProtocolTxChunk {
    double* audio_out;        /* caller-owned 8 kHz sample buffer */
    size_t audio_cap;         /* capacity in doubles */
    size_t audio_len;         /* output: samples written (may be 0 for END/ABORT) */
    uint32_t flags;           /* SOLO_TX_CHUNK_* bitmask */
} SoloProtocolTxChunk;

typedef const SoloPhyVTable* (*SoloProtocolPhyLookupFn)(void* host_ctx, const char* mode_name);
typedef void (*SoloProtocolLogFn)(void* host_ctx, int level, const char* msg);

typedef struct SoloProtocolHost {
    void* ctx;                           /* opaque host pointer passed back to callbacks */
    SoloProtocolPhyLookupFn lookup_phy;  /* resolve a loaded DataPhy vtable by mode name */
    const char* mdl_json;                /* validated MDL JSON for this protocol, or NULL */
    SoloProtocolLogFn log;               /* optional (nullable) structured host logger */
} SoloProtocolHost;

typedef struct SoloProtocolVTable {
    uint32_t abi_version;                /* MUST equal SOLO_PROTOCOL_ABI_VERSION (1u) */
    uint32_t struct_size;                /* MUST equal sizeof(SoloProtocolVTable) */
    const char* protocol_name;           /* canonical lowercase ID, e.g. "solo", "ax25", "ardop" */
    const char* display_name;            /* optional (nullable) human-readable name, e.g. "SoloEngine" */
    const char* version;                 /* optional (nullable) semantic version string */
    const char* license;                 /* optional (nullable) SPDX license identifier */
    const char* description;             /* optional (nullable) 1-line summary for GUI/REST */
    const char* icon_svg;                /* optional (nullable) embedded UTF-8 SVG icon for GUI/web views */
    uint64_t capabilities;               /* SOLO_PROTO_CAP_* bitmask */
    const char* options_schema_json;     /* optional (nullable) JSON array describing set_option() keys */

    /* Size in bytes of per-instance state buffer allocated once by host at startup. */
    size_t (*state_size)(void);

    /* Initialize instance state inside caller-owned `state` buffer. Returns 0 on success. */
    int (*init)(void* state, size_t state_bytes, const SoloProtocolHost* host);

    /* Optional (nullable): release any heap allocations owned by `state` before unload. */
    void (*destroy)(void* state);

    /* Reset idle probe state when returning to multi-protocol watch. */
    void (*reset_idle_probe)(void* state);

    /* Cheap CRC-gated idle probe called every 10 ms (80 samples @ 8 kHz) while listening. */
    void (*probe_idle)(void* state, const double* rx_8k, size_t n_samples,
                       const char* my_call, const char* const* aliases, size_t n_aliases,
                       SoloProtocolProbeResult* out);

    /* Replay recent 8 kHz RX ring buffer (oldest sample first) upon winning idle probe. */
    void (*activate_from_idle)(void* state, const double* recent_rx_8k, size_t n_samples);

    /* Step 10 ms (80 samples @ 8 kHz) when active; writes `n_samples` TX samples to `tx_8k`. */
    void (*step)(void* state, const double* rx_8k, size_t n_samples, double* tx_8k);

    /* --- Session control & state inspection --- */
    void (*set_call)(void* state, const char* call, const char* const* aliases, size_t n_aliases);
    void (*listen)(void* state, int on);
    void (*connect)(void* state, const char* peer, int cap, int tries);
    void (*disconnect)(void* state);
    void (*abort)(void* state);
    void (*write)(void* state, const uint8_t* data, size_t len);
    size_t (*read)(void* state, uint8_t* out, size_t cap);

    int (*session_state)(const void* state);
    const char* (*peer)(const void* state);
    const char* (*tx_submode)(const void* state); /* nullable */
    int (*channel_busy)(const void* state);
    int64_t (*buffered_bytes)(const void* state);
    int64_t (*tx_bytes)(const void* state);
    int64_t (*rx_bytes)(const void* state);

    /* Pop one host event line into `out[0..cap)`. Returns bytes written (excluding NUL), or 0 if empty.
     * `CONNECTED <peer> ...` names the peer first, whichever side called: the host builds the client's
     * `CONNECTED <caller> <callee> <bw>` line from it (core/solo_host/solo_host.cpp). */
    size_t (*take_event)(void* state, char* out, size_t cap);

    /* --- Optional telemetry, modes, tuning & broadcast --- */
    /* Optional (nullable): write current session SNR in dB to `*snr_out`. Returns 1 if available, 0 otherwise. */
    int (*session_snr)(const void* state, double* snr_out);

    /* Optional (nullable): pop one completed RX burst telemetry + tone-wheel/IQ matrix. Returns 1 if popped. */
    int (*take_rx_burst)(void* state, SoloProtocolBurstInfo* out);

    /* Optional (nullable): pop one live mid-burst constellation preview. Returns 1 if popped, 0 if empty. */
    int (*take_rx_preview)(void* state, SoloProtocolBurstInfo* out);

    /* Optional (nullable): write newline-separated supported mode names for `bw_cap` into `out[0..cap)`. */
    size_t (*list_modes)(const void* state, int bw_cap, char* out, size_t cap);

    /* Optional (nullable): set/get protocol-specific string key/value options. set_option returns 0 if it accepts the
     * key and value. Keys the host itself uses are in docs/how-to-build-a-plugin.md: among them `listen_cap`, the widest
     * session to agree to when called ("0" to "2", as connect()'s cap), and `session_cap` (get), the one agreed. */
    int (*set_option)(void* state, const char* key, const char* value);
    size_t (*get_option)(const void* state, const char* key, char* out, size_t cap);

    /* Optional (nullable): connectionless / KISS broadcast sub-table. */
    const SoloProtocolBroadcastVTable* broadcast;

    /* Optional (nullable, additive in ABI v1): pop one look-ahead TX chunk or abort notice.
     * When non-NULL and enabled (e.g. via set_option("stream_tx", "1")), the host drains
     * conditioned TX chunks ahead of real time instead of gathering 10 ms ticks from step().
     * Always sets SOLO_TX_CHUNK_PTT in out->flags when PTT is active, even when returning 0.
     * Returns 1 if a chunk or abort event was popped, 0 otherwise. */
    int (*take_tx_chunk)(void* state, SoloProtocolTxChunk* out);

    /* Optional (nullable, additive in ABI v1): ping sub-table. Must be set, with every call, if `capabilities` has
     * SOLO_PROTO_CAP_PING; not read otherwise. */
    const SoloProtocolPingVTable* ping;
} SoloProtocolVTable;

typedef const SoloProtocolVTable* (*SoloProtocolRegisterFn)(uint32_t host_abi_version);

#ifdef __cplusplus
}
#endif

#endif /* SOLO_PROTOCOL_PLUGIN_H */

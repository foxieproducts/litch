#ifndef LITCH_HINT_H
#define LITCH_HINT_H

#include <stdint.h>

#if defined(_WIN32) && defined(LITCH_HINT_SHARED)
#  if defined(LITCH_HINT_BUILD)
#    define LITCH_HINT_API __declspec(dllexport)
#  else
#    define LITCH_HINT_API __declspec(dllimport)
#  endif
#elif defined(__APPLE__)
#  define LITCH_HINT_API __attribute__((visibility("default"), used))
#elif defined(__GNUC__)
#  define LITCH_HINT_API __attribute__((visibility("default")))
#else
#  define LITCH_HINT_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define LITCH_HINT_ABI_VERSION 1U
#define LITCH_HINT_BUDGET_MS 600U
#define LITCH_HINT_V2_CPU_BUDGET_MS 250U
#define LITCH_HINT_V2_ANALYSIS_BUDGET_MS 5000U
#define LITCH_HINT_PUBLICATION_MINIMUM_MS 500U
#define LITCH_HINT_OPENING_MAX_PLIES 16U
#define LITCH_HINT_FEN_CAPACITY 128U
#define LITCH_HINT_OPENING_PREFIX_CAPACITY 128U

typedef struct litch_hint_engine litch_hint_engine;

enum litch_hint_code {
    LITCH_HINT_OK = 0,
    LITCH_HINT_INVALID_ARGUMENT = -1,
    LITCH_HINT_STALE_REQUEST = -2,
    LITCH_HINT_INTERNAL_ERROR = -3
};

enum litch_hint_status {
    LITCH_HINT_IDLE = 0,
    LITCH_HINT_QUEUED = 1,
    LITCH_HINT_SEARCHING = 2,
    LITCH_HINT_DONE = 3,
    LITCH_HINT_CANCELLED = 4,
    LITCH_HINT_NO_RESULT = 5,
    LITCH_HINT_ERROR = 6
};

enum litch_hint_root_kind {
    LITCH_HINT_ROOT_NONE = 0,
    LITCH_HINT_ROOT_PRELIMINARY = 1,
    LITCH_HINT_ROOT_FULL = 2,
    LITCH_HINT_ROOT_DUCK_COMPOUND = 3,
    LITCH_HINT_ROOT_DUCK_PLACEMENT = 4
};

enum litch_hint_score_kind {
    LITCH_HINT_SCORE_NONE = 0,
    LITCH_HINT_SCORE_PAWN_100 = 1,
    LITCH_HINT_SCORE_MATE_PLIES = 2,
    LITCH_HINT_SCORE_DUCK_PAWN_1000 = 3
};

enum litch_hint_purpose { LITCH_HINT_MANUAL = 1, LITCH_HINT_CPU = 2, LITCH_HINT_COACHING = 3 };
enum litch_hint_phase { LITCH_HINT_CLASSIC = 0, LITCH_HINT_DUCK_COMPOUND = 1, LITCH_HINT_DUCK_PLACEMENT = 2 };

/* The board resolves these policy inputs. No app strength-level remapping.
 * Scalar fields use fixed widths for Dart FFI / Swift / JNI. Square convention:
 * a8=0 .. h1=63, 255=absent; opening prefixes cannot contain promotions.
 * FEN clocks are storage metadata; reversible_halfmoves is the authoritative
 * search clock and 65535 explicitly means unknown. Complete starting history
 * supports book ordering only, not pre-root repetition inside search. */
typedef struct litch_hint_request {
    uint32_t abi_version;
    uint32_t struct_size;
    uint64_t request_id;
    uint32_t purpose;
    uint32_t phase;
    uint32_t selected_level;
    uint32_t effective_level;
    uint32_t quick_classic;
    uint32_t canonical_start;
    uint32_t duck_origin;
    uint32_t budget_ms;
    uint32_t minimum_calculation_ms;
    uint32_t max_nodes;
    uint32_t max_depth;
    uint32_t first_root_node_reserve;
    uint32_t reversible_halfmoves;
    uint32_t rng_seed;
    uint32_t opening_count;
    char fen[128];
    uint8_t opening_from[16];
    uint8_t opening_to[16];
} litch_hint_request;

/* Value snapshot: no borrowed storage or callbacks. from/to/promotion are the
 * chosen move; analyzed_from/to/promotion and score describe the scored root.
 * A sampled novice CPU move therefore cannot masquerade as its coaching score.
 * Placement-only decisions have from=to=255 and no invented scored root.
 * score_kind:0 unavailable,1 Classic pawn100,2 Classic mate plies,3 Duck pawn1000.
 * candidate_source:0 Search,1 Book,2 Seed,255 unavailable. */
typedef struct litch_hint_result {
    uint32_t abi_version;
    uint32_t struct_size;
    uint64_t request_id;
    uint64_t sequence;
    uint32_t status;
    int32_t error_code;
    uint32_t candidate_available;
    uint32_t purpose;
    uint32_t phase;
    uint32_t from;
    uint32_t to;
    uint32_t promotion;
    uint32_t duck_destination;
    uint32_t captured_king;
    uint32_t analyzed_from;
    uint32_t analyzed_to;
    uint32_t analyzed_promotion;
    uint32_t candidate_source;
    uint32_t root_kind;
    uint32_t completed_depth;
    uint32_t completed_nodes;
    uint32_t total_nodes;
    int32_t raw_score;
    uint32_t score_kind;
    int32_t score_value;
    uint32_t score_perspective;
    uint32_t elapsed_ms;
    uint32_t search_ms;
    uint32_t book_ordering_used;
    uint32_t halfmove_clock_known;
    uint32_t pre_root_history_supported;
    uint32_t stack_limited_nodes;
    uint32_t interrupted;
    uint32_t novice_choice_used;
    uint32_t reserved[4];
} litch_hint_result;

LITCH_HINT_API uint32_t litch_hint_abi_version(void);
LITCH_HINT_API const char* litch_hint_policy_id(void); /* Immutable static string. */
LITCH_HINT_API litch_hint_engine* litch_hint_create(void);

/* Destruction cancels and joins the worker. The caller must exclude concurrent
 * API calls once destruction begins and should destroy off its UI thread. */
LITCH_HINT_API void litch_hint_destroy(litch_hint_engine* engine);

/* Copies the request before returning and replaces the one pending mailbox.
 * request_id must be nonzero and strictly increase for this handle. No FEN
 * parse/search runs on the caller. budget_ms is 1..600; minimum_calculation_ms
 * is 0..budget. Fixed embedded resources, one worker. CPU requests retain the
 * board-resolved depth/nodes/seed/selection policy; Hint/Coaching use continuous
 * search publication semantics with their explicit minimum. These bounded
 * requests do not reproduce the board's full 90-second Hint analysis window. */
LITCH_HINT_API int32_t litch_hint_submit(litch_hint_engine* engine,
                                       const litch_hint_request* request);

/* Negotiated board protocol v2 uses the same fixed-size ABI request/result.
 * A single CPU request runs up to 250ms. Manual and Coaching requests can
 * run up to 5000ms. Poll the same id/sequence for progressively completed
 * scored roots. V2 Classic analysis can use the mobile stack allowance while
 * CPU, legacy work and the fixed search table keep their embedded policy.
 * Version-one clients retain their original 600ms bound through submit. */
LITCH_HINT_API int32_t litch_hint_submit_v2(litch_hint_engine* engine,
                                          const litch_hint_request* request);

/* Thread-safe nonblocking snapshot. Set out_result->struct_size to sizeof the
 * struct before calling. An old request returns STALE_REQUEST and no candidate.
 * QUEUED/SEARCHING may carry a scored completed candidate after its publication floor;
 * DONE is final. Caller must still check its board/session/position generation
 * before displaying or sending any candidate. */
LITCH_HINT_API int32_t litch_hint_poll(litch_hint_engine* engine, uint64_t request_id,
                                     litch_hint_result* out_result);

/* Cancels only the matching current request, clears its published candidate,
 * and returns without joining. Calling stop for an old id cannot cancel newer
 * work. Poll becomes CANCELLED immediately; worker cleanup remains serialized. */
LITCH_HINT_API int32_t litch_hint_stop(litch_hint_engine* engine, uint64_t request_id);

#ifdef __cplusplus
}
#endif
#endif

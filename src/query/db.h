#ifndef WC_QUERY_DB_H
#define WC_QUERY_DB_H

#include "ast/ast.h"
#include "core/arena.h"
#include "core/blake3.h"
#include "core/common.h"
#include "diag/diag.h"
#include "sema/sema.h"

typedef enum WcItemChangeKind : u8 {
    WC_CHG_UNCHANGED = 0,
    WC_CHG_BODY_ONLY,
    WC_CHG_INTERFACE_CHANGED,
    WC_CHG_ADDED,
    WC_CHG_REMOVED,
} WcItemChangeKind;

typedef struct WcItemRecord {
    WcStr qualified_name; // e.g. `helper::doubleVal`, `main::Point::translate`
    WcStr short_name;
    WcStr module_name;
    WcStr kind_name; // "fn", "method", "struct", "enum", "trait", "type", "const"
    WcStr file_path;
    WcStr doc;
    WcStr signature; // canonical formatted signature (without body)
    WcSpan span;
    u32 line;
    u32 col;
    bool is_pub;

    char sig_hash[65];  // BLAKE3 hex of interface/signature/layout
    char body_hash[65]; // BLAKE3 hex of normalized body + dependency sig_hashes

    // Forward dependencies (qualified names of symbols this item uses)
    WcStr *deps;
    usize dep_count;
    usize dep_cap;

    // Reverse dependencies (qualified names of symbols that depend on this item)
    WcStr *rdeps;
    usize rdep_count;
    usize rdep_cap;

    // Live pointers (populated when built in-memory, nullptr when loaded from disk cache)
    const WcItem *ast_item;
    const WcSymbol *sem_sym;
    u32 file_id;
} WcItemRecord;

typedef struct WcQueryDb {
    WcArena arena;
    WcItemRecord *items;
    usize item_count;
    usize item_cap;
    WcMap name_to_idx; // hash(qualified_name) -> (idx + 1)
} WcQueryDb;

typedef struct WcImpactChange {
    WcStr qualified_name;
    WcItemChangeKind kind;
    char old_sig_hash[65];
    char new_sig_hash[65];
    char old_body_hash[65];
    char new_body_hash[65];
} WcImpactChange;

typedef struct WcImpactReport {
    WcImpactChange *changes;
    usize change_count;

    // Exact minimal set of downstream symbols impacted by interface changes / removals
    WcStr *blast_radius;
    usize blast_radius_count;

    // Exact minimal set of symbols that must be re-checked / re-emitted
    WcStr *requires_recheck;
    usize requires_recheck_count;

    f64 elapsed_ms;
} WcImpactReport;

void wc_query_db_init(WcQueryDb *db);
void wc_query_db_free(WcQueryDb *db);

// Build a complete content-addressed semantic DB from a checked `WcSemaCtx`.
void wc_query_db_build(WcQueryDb *db, const WcSemaCtx *sema);

// Find an item by exact qualified name OR unique short name.
const WcItemRecord *wc_query_db_find(const WcQueryDb *db, WcStr query_name);

// Persist / load `.wc-cache/index.json`.
bool wc_query_db_save_cache(const WcQueryDb *db, const char *cache_file_path);
bool wc_query_db_load_cache(WcQueryDb *db, const char *cache_file_path);

// Diff `old_db` -> `new_db` and compute exact blast radius via transitive reverse dependencies!
void wc_query_compute_impact(const WcQueryDb *old_db, const WcQueryDb *new_db,
                             WcImpactReport *out_report);
void wc_impact_report_free(WcImpactReport *report);

// High-level JSON query renderers (in src/query/queries.c)
void wc_query_render_index_json(const WcQueryDb *db, WcBuf *out);
bool wc_query_render_symbol_json(const WcQueryDb *db, WcStr name, WcBuf *out);
bool wc_query_render_slice_json(const WcQueryDb *db, const WcSourceMgr *sources, WcStr name,
                                WcBuf *out);
bool wc_query_render_inspect_json(const WcSemaCtx *sema, const WcSemModule *mod,
                                  const WcSourceMgr *sources, u32 byte_offset, WcBuf *out);
void wc_query_render_impact_json(const WcImpactReport *report, const WcDiagEngine *diags,
                                 WcBuf *out);

// Speculative in-memory impact check: replaces `target_path`'s buffer with `proposed_content`
// in memory (never mutating disk), compares against `baseline_db`, validates affected symbols,
// and writes the complete JSON report into `out`.
bool wc_query_speculative_impact(const WcQueryDb *baseline_db, const char *target_path,
                                 WcStr proposed_content, WcBuf *out);

#endif // WC_QUERY_DB_H

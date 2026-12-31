#ifndef WC_SEMA_SEMA_H
#define WC_SEMA_SEMA_H

#include "ast/ast.h"
#include "core/arena.h"
#include "core/common.h"
#include "core/map.h"
#include "diag/diag.h"
#include "sema/types.h"

typedef enum WcSymKind : u8 {
    WC_SYM_FN = 0,
    WC_SYM_STRUCT,
    WC_SYM_ENUM,
    WC_SYM_TRAIT,
    WC_SYM_TYPE_ALIAS,
    WC_SYM_CONST,
    WC_SYM_MODULE,
} WcSymKind;

typedef struct WcSemModule WcSemModule;

typedef struct WcSymbol {
    WcDefId def_id;
    WcSymKind kind;
    WcStr name;
    WcStr qualified_name;
    u32 module_id;
    bool is_pub;
    bool is_builtin;
    WcSpan span;
    WcSemType *type;
    const WcItem *ast_item; // nullptr for builtin stubs
    WcStr *generic_params;
    usize generic_param_count;
    WcSemModule *target_mod; // for WC_SYM_MODULE
} WcSymbol;

typedef struct WcMethodEntry {
    WcDefId target_def_id; // struct/enum DefId this method belongs to
    WcStr name;
    WcSymbol *sym;
    bool has_self;
    bool self_is_ref;
    bool self_is_mut;
} WcMethodEntry;

typedef struct WcImportBinding {
    WcStr local_name;
    WcSymbol *sym; // module symbol or imported item symbol
} WcImportBinding;

struct WcSemModule {
    u32 id;
    WcStr name;
    WcStr dir_path; // directory of this module file for relative imports
    u32 file_id;
    const WcModule *ast;
    bool is_builtin;
    bool indexed;
    bool checked;

    WcSymbol **symbols;
    usize symbol_count;
    usize symbol_cap;
    WcMap symbol_map; // hash(name) -> WcSymbol* (O(1) fast path)

    WcImportBinding *imports;
    usize import_count;
    usize import_cap;
    WcMap import_map; // hash(local_name) -> (import idx + 1)
};

typedef struct WcMonoInstance {
    WcDefId generic_def_id;
    WcSemType **type_args;
    usize type_arg_count;
    WcSemType *instantiated_type;
} WcMonoInstance;

typedef struct WcSemaCtx {
    WcArena arena;
    WcSourceMgr *sources;
    WcDiagEngine *diags;
    WcTypeCtx types;

    WcSemModule **modules;
    usize module_count;
    usize module_cap;
    WcMap module_map; // hash(name) -> (module idx + 1)

    WcSymbol **defs; // indexed by WcDefId (1-based; 0 is unused)
    usize def_count;
    usize def_cap;

    WcMethodEntry *methods;
    usize method_count;
    usize method_cap;
    WcMap method_map; // hash(target_def_id, name) -> (index + 1)

    WcMonoInstance *monos;
    usize mono_count;
    usize mono_cap;
    WcMap mono_map; // structural hash(def_id, args...) -> (mono idx + 1)

    // Side-tables keyed by AST pointer (u64) for Phase 3 WIR & Phase 4 queries:
    WcMap expr_types; // const WcExpr* -> WcSemType*
    WcMap expr_defs;  // const WcExpr* -> WcSymbol*
    WcMap expr_monos; // const WcExpr* -> (mono_idx + 1) for generic call sites

    // Builtin commonly-referenced types
    WcSemType *t_string;
    WcSemType *t_io_error;
    WcSemType *t_allocator;
    WcSemType *t_arena;
    WcSemType *t_file;
    WcSemType *t_char_iter;
    WcSemType *t_line_iter;
} WcSemaCtx;

void wc_sema_init(WcSemaCtx *ctx, WcSourceMgr *sources, WcDiagEngine *diags);
void wc_sema_free(WcSemaCtx *ctx);

// Registers built-in prelude & `std::*` modules (called automatically by wc_sema_init).
void wc_sema_register_builtins(WcSemaCtx *ctx);

// Internal helpers shared across sema compilation units.
WcSemModule *wc_sema_new_module(WcSemaCtx *ctx, WcStr name, WcStr dir_path, u32 file_id,
                                const WcModule *ast, bool is_builtin);
WcSymbol *wc_sema_add_symbol(WcSemaCtx *ctx, WcSemModule *mod, WcSymKind kind, WcStr name,
                             bool is_pub, bool is_builtin, WcSpan span, const WcItem *ast_item);
void wc_sema_add_method(WcSemaCtx *ctx, WcDefId target_def_id, WcSymbol *fn_sym, bool has_self,
                        bool self_is_ref, bool self_is_mut);
WcSymbol *wc_sema_find_in_module(const WcSemModule *mod, WcStr name);
WcSemModule *wc_sema_find_module(const WcSemaCtx *ctx, WcStr name);
WcMethodEntry *wc_sema_find_method(const WcSemaCtx *ctx, WcDefId target_def_id, WcStr name);
usize wc_sema_record_mono(WcSemaCtx *ctx, WcDefId def_id, WcSemType **args, usize arg_count,
                          WcSemType *inst_type);

// Main entry point: runs module/import resolution, type checking, generics, and ownership checks.
WcSemModule *wc_sema_check_module(WcSemaCtx *ctx, const WcModule *ast_mod);

// Query helpers (used by Phase 3 WIR, Phase 4 queries, and tests).
WcSemType *wc_sema_get_expr_type(const WcSemaCtx *ctx, const WcExpr *expr);
WcSymbol *wc_sema_get_expr_sym(const WcSemaCtx *ctx, const WcExpr *expr);
const WcMonoInstance *wc_sema_get_expr_mono(const WcSemaCtx *ctx, const WcExpr *expr);

#endif // WC_SEMA_SEMA_H

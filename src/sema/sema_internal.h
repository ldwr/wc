#ifndef WC_SEMA_INTERNAL_H
#define WC_SEMA_INTERNAL_H

#include "sema/sema.h"

typedef struct WcTypeParamScope {
    WcStr *names;
    usize count;
} WcTypeParamScope;

// Resolve an AST type node into a semantic type within `mod` and active generic params `tparams`.
WcSemType *wc_sema_resolve_type(WcSemaCtx *ctx, WcSemModule *mod, const WcType *ast_ty,
                                WcTypeParamScope tparams);

// Look up a name in `mod` (local declarations, module imports, prelude, or primitives).
WcSymbol *wc_sema_lookup_name(WcSemaCtx *ctx, WcSemModule *mod, WcStr name, WcSpan use_span);

// Look up a qualified path (`a::b::c`) starting in `mod`, enforcing `pub` visibility.
WcSymbol *wc_sema_lookup_path(WcSemaCtx *ctx, WcSemModule *mod, const WcPath *path,
                              WcSemType **out_enum_ty, WcSemVariant **out_variant);

// Check a function/method/test body (type checking + ownership, borrows, escape, exhaustiveness).
void wc_sema_check_fn_body(WcSemaCtx *ctx, WcSemModule *mod, const WcItem *fn_item,
                           WcSemType *fn_type, WcSemType *self_type, WcTypeParamScope tparams,
                           WcStr sym_name);
void wc_sema_check_test_body(WcSemaCtx *ctx, WcSemModule *mod, const WcItem *test_item);
WcSemType *wc_sema_check_const_expr(WcSemaCtx *ctx, WcSemModule *mod, const WcExpr *expr,
                                    WcSemType *expected);

// Emit error when accessing a private symbol from another module (with `pub` fix-it).
void wc_sema_check_visibility(WcSemaCtx *ctx, const WcSemModule *from_mod, const WcSymbol *sym,
                              WcSpan use_span);

#endif // WC_SEMA_INTERNAL_H

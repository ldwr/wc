#ifndef WC_IR_WIR_H
#define WC_IR_WIR_H

#include "ast/ast.h"
#include "core/arena.h"
#include "core/common.h"
#include "diag/diag.h"
#include "sema/sema.h"
#include "sema/types.h"

typedef u32 WcWirVal;
typedef u32 WcWirBlockId;
typedef u32 WcWirLocalId;

#define WC_WIR_VAL_NONE ((WcWirVal)UINT32_MAX)
#define WC_WIR_BLOCK_NONE ((WcWirBlockId)UINT32_MAX)

typedef enum WcWirOp : u8 {
    WIR_CONST_INT = 0,
    WIR_CONST_FLOAT,
    WIR_CONST_BOOL,
    WIR_CONST_CHAR,
    WIR_CONST_STR,
    WIR_CONST_NONE,
    WIR_CONST_VOID,
    WIR_UNINIT,

    // Stack slots & memory
    WIR_SLOT_ADDR,  // %dst = addr $slot
    WIR_LOAD,       // %dst = load %ptr
    WIR_STORE,      // store %ptr, %val  (dst == WC_WIR_VAL_NONE)
    WIR_FIELD_ADDR, // %dst = field_addr %ptr, field_name
    WIR_FIELD_GET,  // %dst = field_get %agg, field_name
    WIR_INDEX_ADDR, // %dst = index_addr %base_ptr, %idx
    WIR_INDEX_GET,  // %dst = index_get %base, %idx
    WIR_SLICE_LEN,  // %dst = slice_len %val

    // Unary, binary & casts
    WIR_UNOP,
    WIR_BINOP,
    WIR_CAST,

    // Aggregates, enums, options & error unions
    WIR_STRUCT_INIT,
    WIR_ARRAY_INIT,
    WIR_ENUM_INIT,
    WIR_ENUM_TAG,
    WIR_ENUM_PAYLOAD,
    WIR_OPTION_SOME,
    WIR_OPTION_IS_SOME,
    WIR_OPTION_UNWRAP,
    WIR_EU_OK,
    WIR_EU_ERR,
    WIR_EU_IS_ERR,
    WIR_EU_UNWRAP_OK,
    WIR_EU_UNWRAP_ERR,

    // String interpolation & calls
    WIR_INTERP_FMT,
    WIR_CALL,
    WIR_CALL_INDIRECT,
} WcWirOp;

typedef struct WcWirInst {
    WcWirOp op;
    WcWirVal dst; // WC_WIR_VAL_NONE for side-effect-only ops like WIR_STORE
    WcSemType *type;
    u32 line; // 1-based source line for #line directives

    union {
        i64 int_val;
        f64 float_val;
        bool bool_val;
        u32 char_val;
        WcStr str_val;
        WcWirLocalId slot;
        struct {
            WcWirVal ptr;
            WcWirVal val;
        } mem;
        struct {
            WcWirVal base;
            WcStr field;
        } field;
        struct {
            WcWirVal base;
            WcWirVal index;
            bool base_is_ptr; // true when base is pointer/ref to aggregate
        } idx;
        struct {
            WcUnaryOp op;
            WcWirVal operand;
        } unop;
        struct {
            WcBinOp op;
            WcWirVal lhs;
            WcWirVal rhs;
        } binop;
        struct {
            WcWirVal src;
            WcSemType *target;
        } cast;
        struct {
            WcStr *field_names;
            WcWirVal *field_vals;
            usize field_count;
        } struct_init;
        struct {
            WcWirVal *elems;
            usize elem_count;
        } array_init;
        struct {
            u32 variant_idx;
            WcStr variant_name;
            WcWirVal *args;
            usize arg_count;
        } enum_init;
        struct {
            WcWirVal val;
            u32 variant_idx;
            u32 field_idx;
        } enum_acc;
        struct {
            WcWirVal val;
        } single;
        struct {
            WcStr *parts;
            usize part_count;
            WcWirVal *vals;
            usize val_count;
        } interp;
        struct {
            WcStr callee_name;
            WcWirVal callee_val; // used by WIR_CALL_INDIRECT
            WcWirVal *args;
            usize arg_count;
        } call;
    };
} WcWirInst;

typedef enum WcWirTermKind : u8 {
    WIR_TERM_NONE = 0,
    WIR_TERM_BR,
    WIR_TERM_CONDBR,
    WIR_TERM_RET,
    WIR_TERM_UNREACHABLE,
} WcWirTermKind;

typedef struct WcWirTerm {
    WcWirTermKind kind;
    u32 line;
    union {
        WcWirBlockId target;
        struct {
            WcWirVal cond;
            WcWirBlockId then_bb;
            WcWirBlockId else_bb;
        } condbr;
        struct {
            WcWirVal val; // WC_WIR_VAL_NONE for void return
        } ret;
    };
} WcWirTerm;

typedef struct WcWirBlock {
    WcWirBlockId id;
    WcStr label;
    WcWirInst *insts;
    usize inst_count;
    usize inst_cap;
    WcWirTerm term;
} WcWirBlock;

typedef struct WcWirLocal {
    WcWirLocalId id;
    WcStr name;
    WcSemType *type;
    bool is_param;
    bool is_mut_ref; // enables C23 `restrict` qualifier on parameter
} WcWirLocal;

typedef struct WcWirFn {
    WcStr name;      // C-safe mangled name (e.g. `w_main`, `w_Point_translate`)
    WcStr orig_name; // original W name
    u32 file_id;
    u32 decl_line;
    bool is_main;
    bool is_test;
    WcStr test_name;
    bool is_extern;
    WcStr extern_abi;
    WcSemType *ret_type;

    WcWirLocal *locals; // params come first [0..param_count-1], then local slots
    usize param_count;
    usize local_count;
    usize local_cap;

    WcWirBlock *blocks;
    usize block_count;
    usize block_cap;

    WcSemType **val_types; // type of SSA value %0..%val_count-1
    usize val_count;
    usize val_cap;
} WcWirFn;

typedef struct WcWirConst {
    WcStr name;
    WcSemType *type;
    i64 int_val;
    f64 float_val;
    bool bool_val;
    WcStr str_val;
    bool is_float;
    bool is_str;
    bool is_bool;
} WcWirConst;

typedef struct WcWirModule {
    WcArena arena;
    const WcSourceMgr *sources;
    u32 entry_file_id;

    WcSemType **user_structs;
    usize struct_count;
    usize struct_cap;

    WcSemType **user_enums;
    usize enum_count;
    usize enum_cap;

    WcWirConst *consts;
    usize const_count;
    usize const_cap;

    WcWirFn **fns;
    usize fn_count;
    usize fn_cap;

    WcWirFn *main_fn; // nullptr if module has no `main`
} WcWirModule;

// Lower a semantically-checked module (and its imported user modules) into WIR.
WcWirModule *wc_wir_lower(WcSemaCtx *sema, WcSemModule *root_mod);
void wc_wir_module_free(WcWirModule *mod);

// Optimize a WIR module in-place (constant folding + dead block elimination).
void wc_wir_optimize(WcWirModule *mod);

// Verify all WIR invariants (SSA definitions, types, terminators, CFG bounds).
bool wc_wir_verify(const WcWirModule *mod, WcDiagEngine *diags);

// Render human-readable SSA WIR text.
void wc_wir_print(const WcWirModule *mod, WcBuf *out);

#endif // WC_IR_WIR_H

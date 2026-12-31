#ifndef WC_AST_AST_H
#define WC_AST_AST_H

#include "core/common.h"
#include "diag/diag.h"
#include "lex/token.h"

typedef struct WcType WcType;
typedef struct WcExpr WcExpr;
typedef struct WcStmt WcStmt;
typedef struct WcPat WcPat;
typedef struct WcItem WcItem;
typedef struct WcBlock WcBlock;

// Qualified path like `std::mem::Allocator` with optional generic args on last segment.
typedef struct WcPath {
    WcSpan span;
    WcStr *segments;
    usize segment_count;
    WcType **generic_args;
    usize generic_arg_count;
} WcPath;

typedef struct WcAttr {
    WcSpan span;
    WcStr name;
    WcStr *args;
    usize arg_count;
} WcAttr;

// --- Types ---

typedef enum WcTypeKind : u8 {
    WC_TYPE_ERROR = 0,
    WC_TYPE_PATH,        // i64, str, Vec[T], std::io::Error
    WC_TYPE_REF,         // &T, &mut T
    WC_TYPE_PTR,         // *T, *mut T
    WC_TYPE_SLICE,       // []T, []mut T
    WC_TYPE_ARRAY,       // [N]T
    WC_TYPE_OPTION,      // ?T
    WC_TYPE_ERROR_UNION, // T!E, !E, !, T!
    WC_TYPE_FN,          // fn(A, B) -> R
} WcTypeKind;

struct WcType {
    WcTypeKind kind;
    WcSpan span;
    union {
        WcPath path;
        struct {
            bool is_mut;
            WcType *inner;
        } ref;
        struct {
            bool is_mut;
            WcType *inner;
        } ptr;
        struct {
            bool is_mut;
            WcType *elem;
        } slice;
        struct {
            WcExpr *len_expr;
            WcType *elem;
        } array;
        struct {
            WcType *inner;
        } option;
        struct {
            WcType *ok_type;  // nullptr means void (for `!` and `!E`)
            WcType *err_type; // nullptr means default std::Error (for `!` and `T!`)
        } error_union;
        struct {
            WcType **params;
            usize param_count;
            WcType *ret_type; // nullptr means void
        } fn_type;
    };
};

// --- Patterns ---

typedef enum WcPatKind : u8 {
    WC_PAT_ERROR = 0,
    WC_PAT_WILDCARD, // _
    WC_PAT_BINDING,  // x, mut x
    WC_PAT_LITERAL,  // 42, 'a', "hi", true, false, none
    WC_PAT_PATH,     // TokenKind::Ident(s), ok(v), err(e), ok
    WC_PAT_RANGE,    // 'a'..='z', 0..10
    WC_PAT_OR,       // A | B
} WcPatKind;

struct WcPat {
    WcPatKind kind;
    WcSpan span;
    union {
        struct {
            bool is_mut;
            WcStr name;
        } binding;
        struct {
            WcExpr *expr;
        } literal;
        struct {
            WcPath path;
            WcPat **args;
            usize arg_count;
            bool has_parens;
        } path;
        struct {
            WcExpr *start;
            WcExpr *end;
            bool inclusive;
        } range;
        struct {
            WcPat **alts;
            usize alt_count;
        } or_pat;
    };
};

// --- Expressions ---

typedef enum WcExprKind : u8 {
    WC_EXPR_ERROR = 0,
    WC_EXPR_INT,
    WC_EXPR_FLOAT,
    WC_EXPR_CHAR,
    WC_EXPR_STRING,
    WC_EXPR_RAW_STRING,
    WC_EXPR_INTERP_STR,
    WC_EXPR_BOOL,
    WC_EXPR_NONE,
    WC_EXPR_UNINIT,
    WC_EXPR_SELF,
    WC_EXPR_OK,  // ok  or  ok(expr)
    WC_EXPR_ERR, // err(expr)
    WC_EXPR_PATH,
    WC_EXPR_UNARY,
    WC_EXPR_BINARY,
    WC_EXPR_CALL,
    WC_EXPR_FIELD,
    WC_EXPR_INDEX,
    WC_EXPR_TRY,   // expr?
    WC_EXPR_CAST,  // expr as Type
    WC_EXPR_CATCH, // expr catch [|e|] fallback
    WC_EXPR_STRUCT_LIT,
    WC_EXPR_ARRAY_LIT,
    WC_EXPR_GROUP,
    WC_EXPR_BLOCK,
    WC_EXPR_UNSAFE_BLOCK,
    WC_EXPR_IF,
    WC_EXPR_MATCH,
    WC_EXPR_RETURN,
    WC_EXPR_BREAK,
    WC_EXPR_CONTINUE,
} WcExprKind;

typedef enum WcUnaryOp : u8 {
    WC_UNOP_NEG,     // -
    WC_UNOP_NOT,     // !
    WC_UNOP_BITNOT,  // ~
    WC_UNOP_REF,     // &
    WC_UNOP_REF_MUT, // &mut
    WC_UNOP_DEREF,   // *
} WcUnaryOp;

typedef enum WcBinOp : u8 {
    WC_BINOP_ADD,
    WC_BINOP_SUB,
    WC_BINOP_MUL,
    WC_BINOP_DIV,
    WC_BINOP_MOD,
    WC_BINOP_WRAP_ADD, // +%
    WC_BINOP_WRAP_SUB, // -%
    WC_BINOP_WRAP_MUL, // *%
    WC_BINOP_SHL,
    WC_BINOP_SHR,
    WC_BINOP_BITAND,
    WC_BINOP_BITXOR,
    WC_BINOP_BITOR,
    WC_BINOP_RANGE,     // ..
    WC_BINOP_RANGE_EQ,  // ..=
    WC_BINOP_EQ,
    WC_BINOP_NEQ,
    WC_BINOP_LT,
    WC_BINOP_LTE,
    WC_BINOP_GT,
    WC_BINOP_GTE,
    WC_BINOP_AND,
    WC_BINOP_OR,
    WC_BINOP_ASSIGN,
    WC_BINOP_ADD_ASSIGN,
    WC_BINOP_SUB_ASSIGN,
    WC_BINOP_MUL_ASSIGN,
    WC_BINOP_DIV_ASSIGN,
    WC_BINOP_MOD_ASSIGN,
    WC_BINOP_AND_ASSIGN,
    WC_BINOP_OR_ASSIGN,
    WC_BINOP_XOR_ASSIGN,
    WC_BINOP_SHL_ASSIGN,
    WC_BINOP_SHR_ASSIGN,
} WcBinOp;

typedef struct WcStructLitField {
    WcSpan span;
    WcStr name;
    WcExpr *value; // nullptr if shorthand `Point { x, y }`
} WcStructLitField;

typedef struct WcMatchArm {
    WcSpan span;
    WcPat *pat;
    WcExpr *guard; // optional `if expr`
    WcExpr *body;
} WcMatchArm;

struct WcBlock {
    WcSpan span;
    WcStmt **stmts;
    usize stmt_count;
};

struct WcExpr {
    WcExprKind kind;
    WcSpan span;
    union {
        WcStr lit; // INT, FLOAT, CHAR, STRING, RAW_STRING
        bool bool_val;
        struct {
            // Alternating literal parts (raw slice text without outer quotes/braces) and exprs.
            // part_count == expr_count + 1
            WcStr *parts;
            usize part_count;
            WcExpr **exprs;
            usize expr_count;
        } interp;
        struct {
            WcExpr *value; // optional for `ok`, required for `err(e)`
        } result_val;
        WcPath path;
        struct {
            WcUnaryOp op;
            WcExpr *operand;
        } unary;
        struct {
            WcBinOp op;
            WcExpr *lhs;
            WcExpr *rhs;
        } binary;
        struct {
            WcExpr *callee;
            WcExpr **args;
            usize arg_count;
        } call;
        struct {
            WcExpr *object;
            WcStr field;
        } field;
        struct {
            WcExpr *object;
            WcExpr *index;
        } index;
        struct {
            WcExpr *operand;
        } try_expr;
        struct {
            WcExpr *expr;
            WcType *target;
        } cast;
        struct {
            WcExpr *lhs;
            WcStr err_binding; // optional `|e|`
            WcExpr *fallback;
        } catch_expr;
        struct {
            WcPath path;
            WcStructLitField *fields;
            usize field_count;
        } struct_lit;
        struct {
            WcExpr **elems;
            usize elem_count;
        } array_lit;
        struct {
            WcExpr *inner;
        } group;
        WcBlock block;
        struct {
            WcExpr *cond;
            WcBlock then_block;
            WcExpr *else_branch; // nullptr, WC_EXPR_IF, or WC_EXPR_BLOCK
        } if_expr;
        struct {
            WcExpr *scrutinee;
            WcMatchArm *arms;
            usize arm_count;
        } match_expr;
    };
};

// --- Statements ---

typedef enum WcStmtKind : u8 {
    WC_STMT_ERROR = 0,
    WC_STMT_VAR,
    WC_STMT_CONST,
    WC_STMT_RETURN,
    WC_STMT_DEFER,
    WC_STMT_ERRDEFER,
    WC_STMT_WHILE,
    WC_STMT_FOR,
    WC_STMT_LOOP,
    WC_STMT_BREAK,
    WC_STMT_CONTINUE,
    WC_STMT_EXPR,
} WcStmtKind;

struct WcStmt {
    WcStmtKind kind;
    WcSpan span;
    union {
        struct {
            bool is_mut;
            WcStr name;
            WcType *type; // optional
            WcExpr *init; // optional
        } var_decl;
        struct {
            WcStr name;
            WcType *type; // optional
            WcExpr *init;
        } const_decl;
        struct {
            WcExpr *value; // optional
        } ret;
        struct {
            WcExpr *body; // expression or block
        } defer_stmt;
        struct {
            WcExpr *cond;
            WcBlock body;
        } while_stmt;
        struct {
            WcPat *pat;
            WcExpr *iter;
            WcBlock body;
        } for_stmt;
        struct {
            WcBlock body;
        } loop_stmt;
        struct {
            WcExpr *value; // optional
        } break_stmt;
        struct {
            WcExpr *expr;
        } expr_stmt;
    };
};

// --- Top-Level Items ---

typedef struct WcParam {
    WcSpan span;
    bool is_mut;
    bool is_self;
    WcStr name;
    WcType *type; // optional for `&self` / `&mut self` / `self` shorthand
    bool self_ref;
    bool self_mut;
} WcParam;

typedef struct WcStructField {
    WcSpan span;
    bool is_pub;
    WcStr doc;
    WcStr name;
    WcType *type;
} WcStructField;

typedef struct WcEnumVariant {
    WcSpan span;
    WcStr doc;
    WcStr name;
    WcType **tuple_types;
    usize tuple_count;
    WcStructField *struct_fields;
    usize struct_field_count;
    WcExpr *discriminant; // optional `= expr`
} WcEnumVariant;

typedef enum WcItemKind : u8 {
    WC_ITEM_ERROR = 0,
    WC_ITEM_IMPORT,
    WC_ITEM_FN,
    WC_ITEM_STRUCT,
    WC_ITEM_ENUM,
    WC_ITEM_TRAIT,
    WC_ITEM_IMPL,
    WC_ITEM_TYPE_ALIAS,
    WC_ITEM_CONST,
    WC_ITEM_TEST,
} WcItemKind;

struct WcItem {
    WcItemKind kind;
    WcSpan span;
    bool is_pub;
    WcStr doc;
    WcAttr *attrs;
    usize attr_count;
    union {
        struct {
            WcStr *segments;
            usize segment_count;
            WcStr *selective; // e.g., import std::mem::{Arena, Allocator}
            usize selective_count;
            WcStr alias; // optional `as alias`
        } import_decl;
        struct {
            WcStr name;
            WcStr extern_abi; // non-empty for `extern "C" fn`
            WcStr *generic_params;
            usize generic_param_count;
            WcParam *params;
            usize param_count;
            WcType *ret_type; // nullptr means void
            bool has_body;
            WcBlock body;
        } fn_decl;
        struct {
            WcStr name;
            WcStr *generic_params;
            usize generic_param_count;
            WcStructField *fields;
            usize field_count;
        } struct_decl;
        struct {
            WcStr name;
            WcStr *generic_params;
            usize generic_param_count;
            WcEnumVariant *variants;
            usize variant_count;
        } enum_decl;
        struct {
            WcStr name;
            WcStr *generic_params;
            usize generic_param_count;
            WcItem **methods;
            usize method_count;
        } trait_decl;
        struct {
            WcStr *generic_params;
            usize generic_param_count;
            WcType *trait_type;  // nullptr for inherent `impl Type { ... }`
            WcType *target_type; // `Type` in `impl Type` or `impl Trait for Type`
            WcItem **items;
            usize item_count;
        } impl_decl;
        struct {
            WcStr name;
            WcStr *generic_params;
            usize generic_param_count;
            WcType *target;
        } type_alias;
        struct {
            WcStr name;
            WcType *type;
            WcExpr *init;
        } const_decl;
        struct {
            WcStr name; // string literal text (unquoted)
            WcBlock body;
        } test_decl;
    };
};

typedef struct WcModule {
    u32 file_id;
    WcSpan span;
    WcItem **items;
    usize item_count;
} WcModule;

const char *wc_unop_str(WcUnaryOp op);
const char *wc_binop_str(WcBinOp op);

// Render AST module as structured JSON (for tools, snapshots, and AI agents).
void wc_ast_render_json(const WcModule *mod, const WcSourceMgr *sources, WcBuf *out);

#endif // WC_AST_AST_H

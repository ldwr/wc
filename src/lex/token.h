#ifndef WC_LEX_TOKEN_H
#define WC_LEX_TOKEN_H

#include "core/common.h"
#include "diag/diag.h"

typedef enum WcTokenKind : u16 {
    WC_TOK_EOF = 0,
    WC_TOK_INVALID,

    // Identifiers & literals
    WC_TOK_IDENT,
    WC_TOK_INT,
    WC_TOK_FLOAT,
    WC_TOK_CHAR,
    WC_TOK_STRING,     // "plain string"
    WC_TOK_RAW_STRING, // `raw string`
    WC_TOK_STR_START,  // "prefix {
    WC_TOK_STR_MID,    // } middle {
    WC_TOK_STR_END,    // } suffix"
    WC_TOK_DOC_COMMENT,

    // Keywords
    WC_TOK_KW_IMPORT,
    WC_TOK_KW_PUB,
    WC_TOK_KW_FN,
    WC_TOK_KW_IMPL,
    WC_TOK_KW_SELF,
    WC_TOK_KW_VAR,
    WC_TOK_KW_MUT,
    WC_TOK_KW_CONST,
    WC_TOK_KW_STRUCT,
    WC_TOK_KW_ENUM,
    WC_TOK_KW_TRAIT,
    WC_TOK_KW_TYPE,
    WC_TOK_KW_IF,
    WC_TOK_KW_ELSE,
    WC_TOK_KW_MATCH,
    WC_TOK_KW_FOR,
    WC_TOK_KW_IN,
    WC_TOK_KW_WHILE,
    WC_TOK_KW_LOOP,
    WC_TOK_KW_BREAK,
    WC_TOK_KW_CONTINUE,
    WC_TOK_KW_RETURN,
    WC_TOK_KW_DEFER,
    WC_TOK_KW_ERRDEFER,
    WC_TOK_KW_CATCH,
    WC_TOK_KW_OK,
    WC_TOK_KW_ERR,
    WC_TOK_KW_NONE,
    WC_TOK_KW_TRUE,
    WC_TOK_KW_FALSE,
    WC_TOK_KW_AS,
    WC_TOK_KW_UNSAFE,
    WC_TOK_KW_EXTERN,
    WC_TOK_KW_UNINIT,
    WC_TOK_KW_TEST,

    // Punctuation & delimiters
    WC_TOK_LPAREN,    // (
    WC_TOK_RPAREN,    // )
    WC_TOK_LBRACKET,  // [
    WC_TOK_RBRACKET,  // ]
    WC_TOK_LBRACE,    // {
    WC_TOK_RBRACE,    // }
    WC_TOK_COMMA,     // ,
    WC_TOK_SEMI,      // ;
    WC_TOK_COLON,     // :
    WC_TOK_COLON2,    // ::
    WC_TOK_DOT,       // .
    WC_TOK_DOT2,      // ..
    WC_TOK_DOT2_EQ,   // ..=
    WC_TOK_ARROW,     // ->
    WC_TOK_FAT_ARROW, // =>
    WC_TOK_QUESTION,  // ?
    WC_TOK_AT,        // @

    // Operators
    WC_TOK_PLUS,       // +
    WC_TOK_MINUS,      // -
    WC_TOK_STAR,       // *
    WC_TOK_SLASH,      // /
    WC_TOK_PERCENT,    // %
    WC_TOK_PLUS_PCT,   // +%  (wrapping add)
    WC_TOK_MINUS_PCT,  // -%  (wrapping sub)
    WC_TOK_STAR_PCT,   // *%  (wrapping mul)
    WC_TOK_BANG,       // !
    WC_TOK_TILDE,      // ~
    WC_TOK_AMP,        // &
    WC_TOK_PIPE,       // |
    WC_TOK_CARET,      // ^
    WC_TOK_SHL,        // <<
    WC_TOK_SHR,        // >>
    WC_TOK_AMP2,       // &&
    WC_TOK_PIPE2,      // ||
    WC_TOK_EQ,         // =
    WC_TOK_EQ2,        // ==
    WC_TOK_BANG_EQ,    // !=
    WC_TOK_LT,         // <
    WC_TOK_LT_EQ,      // <=
    WC_TOK_GT,         // >
    WC_TOK_GT_EQ,      // >=
    WC_TOK_PLUS_EQ,    // +=
    WC_TOK_MINUS_EQ,   // -=
    WC_TOK_STAR_EQ,    // *=
    WC_TOK_SLASH_EQ,   // /=
    WC_TOK_PERCENT_EQ, // %=
    WC_TOK_AMP_EQ,     // &=
    WC_TOK_PIPE_EQ,    // |=
    WC_TOK_CARET_EQ,   // ^=
    WC_TOK_SHL_EQ,     // <<=
    WC_TOK_SHR_EQ,     // >>=
} WcTokenKind;

typedef struct WcToken {
    WcTokenKind kind;
    bool newline_before;
    WcSpan span;
    WcStr text;
} WcToken;

const char *wc_token_kind_name(WcTokenKind kind);

#endif // WC_LEX_TOKEN_H

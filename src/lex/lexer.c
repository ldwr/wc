#include "lex/lexer.h"
#include "core/vec.h"

const char *wc_token_kind_name(WcTokenKind kind) {
    switch (kind) {
    case WC_TOK_EOF: return "EOF";
    case WC_TOK_INVALID: return "INVALID";
    case WC_TOK_IDENT: return "IDENT";
    case WC_TOK_INT: return "INT";
    case WC_TOK_FLOAT: return "FLOAT";
    case WC_TOK_CHAR: return "CHAR";
    case WC_TOK_STRING: return "STRING";
    case WC_TOK_RAW_STRING: return "RAW_STRING";
    case WC_TOK_STR_START: return "STR_START";
    case WC_TOK_STR_MID: return "STR_MID";
    case WC_TOK_STR_END: return "STR_END";
    case WC_TOK_DOC_COMMENT: return "DOC_COMMENT";
    case WC_TOK_KW_IMPORT: return "import";
    case WC_TOK_KW_PUB: return "pub";
    case WC_TOK_KW_FN: return "fn";
    case WC_TOK_KW_IMPL: return "impl";
    case WC_TOK_KW_SELF: return "self";
    case WC_TOK_KW_VAR: return "var";
    case WC_TOK_KW_MUT: return "mut";
    case WC_TOK_KW_CONST: return "const";
    case WC_TOK_KW_STRUCT: return "struct";
    case WC_TOK_KW_ENUM: return "enum";
    case WC_TOK_KW_TRAIT: return "trait";
    case WC_TOK_KW_TYPE: return "type";
    case WC_TOK_KW_IF: return "if";
    case WC_TOK_KW_ELSE: return "else";
    case WC_TOK_KW_MATCH: return "match";
    case WC_TOK_KW_FOR: return "for";
    case WC_TOK_KW_IN: return "in";
    case WC_TOK_KW_WHILE: return "while";
    case WC_TOK_KW_LOOP: return "loop";
    case WC_TOK_KW_BREAK: return "break";
    case WC_TOK_KW_CONTINUE: return "continue";
    case WC_TOK_KW_RETURN: return "return";
    case WC_TOK_KW_DEFER: return "defer";
    case WC_TOK_KW_ERRDEFER: return "errdefer";
    case WC_TOK_KW_CATCH: return "catch";
    case WC_TOK_KW_OK: return "ok";
    case WC_TOK_KW_ERR: return "err";
    case WC_TOK_KW_NONE: return "none";
    case WC_TOK_KW_TRUE: return "true";
    case WC_TOK_KW_FALSE: return "false";
    case WC_TOK_KW_AS: return "as";
    case WC_TOK_KW_UNSAFE: return "unsafe";
    case WC_TOK_KW_EXTERN: return "extern";
    case WC_TOK_KW_UNINIT: return "uninit";
    case WC_TOK_KW_TEST: return "test";
    case WC_TOK_LPAREN: return "(";
    case WC_TOK_RPAREN: return ")";
    case WC_TOK_LBRACKET: return "[";
    case WC_TOK_RBRACKET: return "]";
    case WC_TOK_LBRACE: return "{";
    case WC_TOK_RBRACE: return "}";
    case WC_TOK_COMMA: return ",";
    case WC_TOK_SEMI: return ";";
    case WC_TOK_COLON: return ":";
    case WC_TOK_COLON2: return "::";
    case WC_TOK_DOT: return ".";
    case WC_TOK_DOT2: return "..";
    case WC_TOK_DOT2_EQ: return "..=";
    case WC_TOK_ARROW: return "->";
    case WC_TOK_FAT_ARROW: return "=>";
    case WC_TOK_QUESTION: return "?";
    case WC_TOK_AT: return "@";
    case WC_TOK_PLUS: return "+";
    case WC_TOK_MINUS: return "-";
    case WC_TOK_STAR: return "*";
    case WC_TOK_SLASH: return "/";
    case WC_TOK_PERCENT: return "%";
    case WC_TOK_PLUS_PCT: return "+%";
    case WC_TOK_MINUS_PCT: return "-%";
    case WC_TOK_STAR_PCT: return "*%";
    case WC_TOK_BANG: return "!";
    case WC_TOK_TILDE: return "~";
    case WC_TOK_AMP: return "&";
    case WC_TOK_PIPE: return "|";
    case WC_TOK_CARET: return "^";
    case WC_TOK_SHL: return "<<";
    case WC_TOK_SHR: return ">>";
    case WC_TOK_AMP2: return "&&";
    case WC_TOK_PIPE2: return "||";
    case WC_TOK_EQ: return "=";
    case WC_TOK_EQ2: return "==";
    case WC_TOK_BANG_EQ: return "!=";
    case WC_TOK_LT: return "<";
    case WC_TOK_LT_EQ: return "<=";
    case WC_TOK_GT: return ">";
    case WC_TOK_GT_EQ: return ">=";
    case WC_TOK_PLUS_EQ: return "+=";
    case WC_TOK_MINUS_EQ: return "-=";
    case WC_TOK_STAR_EQ: return "*=";
    case WC_TOK_SLASH_EQ: return "/=";
    case WC_TOK_PERCENT_EQ: return "%=";
    case WC_TOK_AMP_EQ: return "&=";
    case WC_TOK_PIPE_EQ: return "|=";
    case WC_TOK_CARET_EQ: return "^=";
    case WC_TOK_SHL_EQ: return "<<=";
    case WC_TOK_SHR_EQ: return ">>=";
    }
    return "UNKNOWN";
}

static inline bool is_alpha(char c) {
    u8 u = (u8)c;
    return (u8)((u | 0x20U) - (u8)'a') <= 25U || u == '_' || u >= 0x80U;
}

static inline bool is_digit(char c) {
    return (u8)((u8)c - (u8)'0') <= 9U;
}

static inline bool is_hex_digit(char c) {
    u8 u = (u8)c;
    return (u8)(u - (u8)'0') <= 9U || (u8)((u | 0x20U) - (u8)'a') <= 5U;
}

static inline bool is_alnum(char c) {
    u8 u = (u8)c;
    return (u8)((u | 0x20U) - (u8)'a') <= 25U || (u8)(u - (u8)'0') <= 9U || u == '_' ||
           u >= 0x80U;
}

static inline WcToken make_tok(const WcLexer *lex, WcTokenKind kind, usize start, usize end,
                               bool newline_before) {
    return (WcToken){
        .kind = kind,
        .newline_before = newline_before,
        .span = (WcSpan){.file_id = lex->file_id, .start = (u32)start, .end = (u32)end},
        .text = (WcStr){.data = lex->src + start, .len = end - start},
    };
}

static WcTokenKind lookup_keyword(WcStr s) {
    const char *d = s.data;
    switch (s.len) {
    case 2:
        switch (d[0]) {
        case 'a':
            if (d[1] == 's') return WC_TOK_KW_AS;
            break;
        case 'f':
            if (d[1] == 'n') return WC_TOK_KW_FN;
            break;
        case 'i':
            if (d[1] == 'f') return WC_TOK_KW_IF;
            if (d[1] == 'n') return WC_TOK_KW_IN;
            break;
        case 'o':
            if (d[1] == 'k') return WC_TOK_KW_OK;
            break;
        default:
            break;
        }
        return WC_TOK_IDENT;
    case 3:
        switch (d[0]) {
        case 'e':
            if (memcmp(d + 1, "rr", 2) == 0) return WC_TOK_KW_ERR;
            break;
        case 'f':
            if (memcmp(d + 1, "or", 2) == 0) return WC_TOK_KW_FOR;
            break;
        case 'm':
            if (memcmp(d + 1, "ut", 2) == 0) return WC_TOK_KW_MUT;
            break;
        case 'p':
            if (memcmp(d + 1, "ub", 2) == 0) return WC_TOK_KW_PUB;
            break;
        case 'v':
            if (memcmp(d + 1, "ar", 2) == 0) return WC_TOK_KW_VAR;
            break;
        default:
            break;
        }
        return WC_TOK_IDENT;
    case 4:
        switch (d[0]) {
        case 'e':
            if (memcmp(d + 1, "lse", 3) == 0) return WC_TOK_KW_ELSE;
            if (memcmp(d + 1, "num", 3) == 0) return WC_TOK_KW_ENUM;
            break;
        case 'i':
            if (memcmp(d + 1, "mpl", 3) == 0) return WC_TOK_KW_IMPL;
            break;
        case 'l':
            if (memcmp(d + 1, "oop", 3) == 0) return WC_TOK_KW_LOOP;
            break;
        case 'n':
            if (memcmp(d + 1, "one", 3) == 0) return WC_TOK_KW_NONE;
            break;
        case 's':
            if (memcmp(d + 1, "elf", 3) == 0) return WC_TOK_KW_SELF;
            break;
        case 't':
            if (memcmp(d + 1, "est", 3) == 0) return WC_TOK_KW_TEST;
            if (memcmp(d + 1, "rue", 3) == 0) return WC_TOK_KW_TRUE;
            if (memcmp(d + 1, "ype", 3) == 0) return WC_TOK_KW_TYPE;
            break;
        default:
            break;
        }
        return WC_TOK_IDENT;
    case 5:
        switch (d[0]) {
        case 'b':
            if (memcmp(d + 1, "reak", 4) == 0) return WC_TOK_KW_BREAK;
            break;
        case 'c':
            if (memcmp(d + 1, "atch", 4) == 0) return WC_TOK_KW_CATCH;
            if (memcmp(d + 1, "onst", 4) == 0) return WC_TOK_KW_CONST;
            break;
        case 'd':
            if (memcmp(d + 1, "efer", 4) == 0) return WC_TOK_KW_DEFER;
            break;
        case 'f':
            if (memcmp(d + 1, "alse", 4) == 0) return WC_TOK_KW_FALSE;
            break;
        case 'm':
            if (memcmp(d + 1, "atch", 4) == 0) return WC_TOK_KW_MATCH;
            break;
        case 't':
            if (memcmp(d + 1, "rait", 4) == 0) return WC_TOK_KW_TRAIT;
            break;
        case 'w':
            if (memcmp(d + 1, "hile", 4) == 0) return WC_TOK_KW_WHILE;
            break;
        default:
            break;
        }
        return WC_TOK_IDENT;
    case 6:
        switch (d[0]) {
        case 'e':
            if (memcmp(d + 1, "xtern", 5) == 0) return WC_TOK_KW_EXTERN;
            break;
        case 'i':
            if (memcmp(d + 1, "mport", 5) == 0) return WC_TOK_KW_IMPORT;
            break;
        case 'r':
            if (memcmp(d + 1, "eturn", 5) == 0) return WC_TOK_KW_RETURN;
            break;
        case 's':
            if (memcmp(d + 1, "truct", 5) == 0) return WC_TOK_KW_STRUCT;
            break;
        case 'u':
            if (memcmp(d + 1, "ninit", 5) == 0) return WC_TOK_KW_UNINIT;
            if (memcmp(d + 1, "nsafe", 5) == 0) return WC_TOK_KW_UNSAFE;
            break;
        default:
            break;
        }
        return WC_TOK_IDENT;
    case 8:
        switch (d[0]) {
        case 'c':
            if (memcmp(d + 1, "ontinue", 7) == 0) return WC_TOK_KW_CONTINUE;
            break;
        case 'e':
            if (memcmp(d + 1, "rrdefer", 7) == 0) return WC_TOK_KW_ERRDEFER;
            break;
        default:
            break;
        }
        return WC_TOK_IDENT;
    default:
        return WC_TOK_IDENT;
    }
}

void wc_lexer_init(WcLexer *lex, const WcSourceFile *file, WcDiagEngine *diags) {
    lex->file_id = file->id;
    lex->src = file->content.data;
    lex->len = file->content.len;
    lex->pos = 0;
    lex->diags = diags;
    lex->interp_depth = 0;
    // Skip optional UTF-8 BOM
    if (lex->len >= 3 && (u8)lex->src[0] == 0xEF && (u8)lex->src[1] == 0xBB &&
        (u8)lex->src[2] == 0xBF) {
        lex->pos = 3;
    }
}

// Lexes the body of a double-quoted string starting at `start` (either after '"' or after '}').
static WcToken lex_string_segment(WcLexer *lex, usize tok_start, bool is_continuation,
                                  bool newline_before) {
    const char *src = lex->src;
    usize len = lex->len;
    usize pos = lex->pos;

    while (pos < len) {
        char c = src[pos];
        if (c == '\\') {
            pos++;
            if (pos < len) {
                pos++;
            }
            continue;
        }
        if (c == '"') {
            pos++;
            lex->pos = pos;
            return make_tok(lex, is_continuation ? WC_TOK_STR_END : WC_TOK_STRING, tok_start, pos,
                            newline_before);
        }
        if (c == '{') {
            if (pos + 1 < len && src[pos + 1] == '{') {
                // Escaped literal brace "{{"
                pos += 2;
                continue;
            }
            pos++; // consume '{'
            lex->pos = pos;
            if (lex->interp_depth < WC_LEXER_MAX_INTERP_DEPTH) {
                lex->interp_brace_depth[lex->interp_depth++] = 0;
            } else if (lex->diags != nullptr) {
                wc_diag_emit(lex->diags, WC_DIAG_ERROR, "W0005",
                             (WcSpan){lex->file_id, (u32)tok_start, (u32)pos},
                             "string interpolation nesting exceeds maximum depth (%d)",
                             WC_LEXER_MAX_INTERP_DEPTH);
            }
            return make_tok(lex, is_continuation ? WC_TOK_STR_MID : WC_TOK_STR_START, tok_start,
                            pos, newline_before);
        }
        if (c == '}' && pos + 1 < len && src[pos + 1] == '}') {
            // Escaped literal brace "}}"
            pos += 2;
            continue;
        }
        if (c == '\n') {
            lex->pos = pos;
            if (lex->diags != nullptr) {
                wc_diag_emit(lex->diags, WC_DIAG_ERROR, "W0002",
                             (WcSpan){lex->file_id, (u32)tok_start, (u32)pos},
                             "unterminated string literal");
            }
            return make_tok(lex, WC_TOK_INVALID, tok_start, pos, newline_before);
        }
        pos++;
    }

    lex->pos = pos;
    if (lex->diags != nullptr) {
        wc_diag_emit(lex->diags, WC_DIAG_ERROR, "W0002",
                     (WcSpan){lex->file_id, (u32)tok_start, (u32)pos},
                     "unterminated string literal at end of file");
    }
    return make_tok(lex, WC_TOK_INVALID, tok_start, pos, newline_before);
}

static WcToken lex_number(WcLexer *lex, bool newline_before) {
    const char *src = lex->src;
    usize len = lex->len;
    usize start = lex->pos;
    usize pos = start;
    bool is_float = false;

    if (src[pos] == '0' && pos + 1 < len) {
        char prefix = src[pos + 1];
        if (prefix == 'x' || prefix == 'X') {
            pos += 2;
            while (pos < len && (is_hex_digit(src[pos]) || src[pos] == '_')) {
                pos++;
            }
            lex->pos = pos;
            return make_tok(lex, WC_TOK_INT, start, pos, newline_before);
        }
        if (prefix == 'b' || prefix == 'B') {
            pos += 2;
            while (pos < len && (src[pos] == '0' || src[pos] == '1' || src[pos] == '_')) {
                pos++;
            }
            lex->pos = pos;
            return make_tok(lex, WC_TOK_INT, start, pos, newline_before);
        }
        if (prefix == 'o' || prefix == 'O') {
            pos += 2;
            while (pos < len && ((u8)((u8)src[pos] - (u8)'0') <= 7U || src[pos] == '_')) {
                pos++;
            }
            lex->pos = pos;
            return make_tok(lex, WC_TOK_INT, start, pos, newline_before);
        }
    }

    while (pos < len && (is_digit(src[pos]) || src[pos] == '_')) {
        pos++;
    }
    // Only consume '.' as float decimal if followed by a digit (avoids consuming '..' or '.method()')
    if (pos + 1 < len && src[pos] == '.' && is_digit(src[pos + 1])) {
        is_float = true;
        pos += 2;
        while (pos < len && (is_digit(src[pos]) || src[pos] == '_')) {
            pos++;
        }
    }
    if (pos < len && (src[pos] == 'e' || src[pos] == 'E')) {
        is_float = true;
        pos++;
        if (pos < len && (src[pos] == '+' || src[pos] == '-')) {
            pos++;
        }
        while (pos < len && (is_digit(src[pos]) || src[pos] == '_')) {
            pos++;
        }
    }

    lex->pos = pos;
    return make_tok(lex, is_float ? WC_TOK_FLOAT : WC_TOK_INT, start, pos, newline_before);
}

WcToken wc_lexer_next(WcLexer *lex) {
    const char *src = lex->src;
    usize len = lex->len;
    usize pos = lex->pos;
    bool newline_before = false;

    // Skip whitespace & non-doc comments
    for (;;) {
        while (pos < len) {
            char ws = src[pos];
            if (ws == ' ' || ws == '\t' || ws == '\r') {
                pos++;
            } else if (ws == '\n') {
                newline_before = true;
                pos++;
            } else {
                break;
            }
        }

        if (pos + 1 < len && src[pos] == '/') {
            char next_ch = src[pos + 1];
            if (next_ch == '/') {
                // Doc comment `///` (not `////`)
                if (pos + 2 < len && src[pos + 2] == '/' &&
                    (pos + 3 >= len || src[pos + 3] != '/')) {
                    usize doc_start = pos;
                    pos += 3;
                    while (pos < len && src[pos] != '\n') {
                        pos++;
                    }
                    usize doc_end = pos;
                    if (doc_end > doc_start && src[doc_end - 1] == '\r') {
                        doc_end--;
                    }
                    lex->pos = pos;
                    return make_tok(lex, WC_TOK_DOC_COMMENT, doc_start, doc_end, newline_before);
                }
                // Regular line comment
                pos += 2;
                while (pos < len && src[pos] != '\n') {
                    pos++;
                }
                continue;
            }

            if (next_ch == '*') {
                usize cmt_start = pos;
                pos += 2;
                u32 depth = 1;
                while (pos < len && depth > 0) {
                    if (pos + 1 < len && src[pos] == '/' && src[pos + 1] == '*') {
                        depth++;
                        pos += 2;
                    } else if (pos + 1 < len && src[pos] == '*' && src[pos + 1] == '/') {
                        depth--;
                        pos += 2;
                    } else {
                        if (src[pos] == '\n') {
                            newline_before = true;
                        }
                        pos++;
                    }
                }
                if (depth > 0 && lex->diags != nullptr) {
                    wc_diag_emit(lex->diags, WC_DIAG_ERROR, "W0001",
                                 (WcSpan){lex->file_id, (u32)cmt_start, (u32)pos},
                                 "unterminated block comment");
                }
                continue;
            }
        }

        break;
    }

    if (pos >= len) {
        lex->pos = pos;
        return make_tok(lex, WC_TOK_EOF, pos, pos, newline_before);
    }

    usize start = pos;
    char c = src[pos];

    // Identifiers and keywords
    if (is_alpha(c)) {
        pos++;
        while (pos < len && is_alnum(src[pos])) {
            pos++;
        }
        lex->pos = pos;
        WcStr text = (WcStr){.data = src + start, .len = pos - start};
        WcTokenKind kind = lookup_keyword(text);
        return make_tok(lex, kind, start, pos, newline_before);
    }

    // Numbers
    if (is_digit(c)) {
        lex->pos = pos;
        return lex_number(lex, newline_before);
    }

    // Double-quoted strings (with interpolation)
    if (c == '"') {
        lex->pos = pos + 1;
        return lex_string_segment(lex, start, false, newline_before);
    }

    // Raw strings (`...`)
    if (c == '`') {
        pos++;
        while (pos < len && src[pos] != '`') {
            pos++;
        }
        if (pos >= len) {
            lex->pos = pos;
            if (lex->diags != nullptr) {
                wc_diag_emit(lex->diags, WC_DIAG_ERROR, "W0002",
                             (WcSpan){lex->file_id, (u32)start, (u32)pos},
                             "unterminated raw string literal");
            }
            return make_tok(lex, WC_TOK_INVALID, start, pos, newline_before);
        }
        pos++;
        lex->pos = pos;
        return make_tok(lex, WC_TOK_RAW_STRING, start, pos, newline_before);
    }

    // Char literals
    if (c == '\'') {
        pos++;
        if (pos < len && src[pos] == '\\') {
            pos++;
            if (pos < len) {
                char esc = src[pos++];
                if (esc == 'u' && pos < len && src[pos] == '{') {
                    while (pos < len && src[pos] != '}' && src[pos] != '\n') {
                        pos++;
                    }
                    if (pos < len && src[pos] == '}') {
                        pos++;
                    }
                } else if (esc == 'x') {
                    if (pos < len && is_hex_digit(src[pos])) pos++;
                    if (pos < len && is_hex_digit(src[pos])) pos++;
                }
            }
        } else if (pos < len && src[pos] != '\'' && src[pos] != '\n') {
            // Advance one UTF-8 scalar
            u8 lead = (u8)src[pos++];
            if ((lead & 0xE0) == 0xC0 && pos < len) pos++;
            else if ((lead & 0xF0) == 0xE0 && pos + 1 < len) pos += 2;
            else if ((lead & 0xF8) == 0xF0 && pos + 2 < len) pos += 3;
        }
        if (pos < len && src[pos] == '\'') {
            pos++;
            lex->pos = pos;
            return make_tok(lex, WC_TOK_CHAR, start, pos, newline_before);
        }
        lex->pos = pos;
        if (lex->diags != nullptr) {
            wc_diag_emit(lex->diags, WC_DIAG_ERROR, "W0003",
                         (WcSpan){lex->file_id, (u32)start, (u32)pos},
                         "unterminated character literal");
        }
        return make_tok(lex, WC_TOK_INVALID, start, pos, newline_before);
    }

    // Track brace nesting inside string interpolations
    if (c == '{') {
        lex->pos = pos + 1;
        if (lex->interp_depth > 0) {
            lex->interp_brace_depth[lex->interp_depth - 1]++;
        }
        return make_tok(lex, WC_TOK_LBRACE, start, pos + 1, newline_before);
    }

    if (c == '}') {
        lex->pos = pos + 1;
        if (lex->interp_depth > 0) {
            if (lex->interp_brace_depth[lex->interp_depth - 1] == 0) {
                // Closing brace ends this interpolation expression; resume lexing string!
                lex->interp_depth--;
                return lex_string_segment(lex, start, true, newline_before);
            }
            lex->interp_brace_depth[lex->interp_depth - 1]--;
        }
        return make_tok(lex, WC_TOK_RBRACE, start, pos + 1, newline_before);
    }

    // Operators and punctuation
    pos++;
    char next = pos < len ? src[pos] : '\0';
    WcTokenKind kind = WC_TOK_INVALID;
    switch (c) {
    case '(': kind = WC_TOK_LPAREN; break;
    case ')': kind = WC_TOK_RPAREN; break;
    case '[': kind = WC_TOK_LBRACKET; break;
    case ']': kind = WC_TOK_RBRACKET; break;
    case ',': kind = WC_TOK_COMMA; break;
    case ';': kind = WC_TOK_SEMI; break;
    case '?': kind = WC_TOK_QUESTION; break;
    case '@': kind = WC_TOK_AT; break;
    case '~': kind = WC_TOK_TILDE; break;

    case ':':
        if (next == ':') {
            pos++;
            kind = WC_TOK_COLON2;
        } else {
            kind = WC_TOK_COLON;
        }
        break;

    case '.':
        if (next == '.') {
            pos++;
            if (pos < len && src[pos] == '=') {
                pos++;
                kind = WC_TOK_DOT2_EQ;
            } else {
                kind = WC_TOK_DOT2;
            }
        } else {
            kind = WC_TOK_DOT;
        }
        break;

    case '+':
        if (next == '%') {
            pos++;
            kind = WC_TOK_PLUS_PCT;
        } else if (next == '=') {
            pos++;
            kind = WC_TOK_PLUS_EQ;
        } else {
            kind = WC_TOK_PLUS;
        }
        break;

    case '-':
        if (next == '>') {
            pos++;
            kind = WC_TOK_ARROW;
        } else if (next == '%') {
            pos++;
            kind = WC_TOK_MINUS_PCT;
        } else if (next == '=') {
            pos++;
            kind = WC_TOK_MINUS_EQ;
        } else {
            kind = WC_TOK_MINUS;
        }
        break;

    case '*':
        if (next == '%') {
            pos++;
            kind = WC_TOK_STAR_PCT;
        } else if (next == '=') {
            pos++;
            kind = WC_TOK_STAR_EQ;
        } else {
            kind = WC_TOK_STAR;
        }
        break;

    case '/':
        if (next == '=') {
            pos++;
            kind = WC_TOK_SLASH_EQ;
        } else {
            kind = WC_TOK_SLASH;
        }
        break;

    case '%':
        if (next == '=') {
            pos++;
            kind = WC_TOK_PERCENT_EQ;
        } else {
            kind = WC_TOK_PERCENT;
        }
        break;

    case '=':
        if (next == '=') {
            pos++;
            kind = WC_TOK_EQ2;
        } else if (next == '>') {
            pos++;
            kind = WC_TOK_FAT_ARROW;
        } else {
            kind = WC_TOK_EQ;
        }
        break;

    case '!':
        if (next == '=') {
            pos++;
            kind = WC_TOK_BANG_EQ;
        } else {
            kind = WC_TOK_BANG;
        }
        break;

    case '<':
        if (next == '<') {
            pos++;
            if (pos < len && src[pos] == '=') {
                pos++;
                kind = WC_TOK_SHL_EQ;
            } else {
                kind = WC_TOK_SHL;
            }
        } else if (next == '=') {
            pos++;
            kind = WC_TOK_LT_EQ;
        } else {
            kind = WC_TOK_LT;
        }
        break;

    case '>':
        if (next == '>') {
            pos++;
            if (pos < len && src[pos] == '=') {
                pos++;
                kind = WC_TOK_SHR_EQ;
            } else {
                kind = WC_TOK_SHR;
            }
        } else if (next == '=') {
            pos++;
            kind = WC_TOK_GT_EQ;
        } else {
            kind = WC_TOK_GT;
        }
        break;

    case '&':
        if (next == '&') {
            pos++;
            kind = WC_TOK_AMP2;
        } else if (next == '=') {
            pos++;
            kind = WC_TOK_AMP_EQ;
        } else {
            kind = WC_TOK_AMP;
        }
        break;

    case '|':
        if (next == '|') {
            pos++;
            kind = WC_TOK_PIPE2;
        } else if (next == '=') {
            pos++;
            kind = WC_TOK_PIPE_EQ;
        } else {
            kind = WC_TOK_PIPE;
        }
        break;

    case '^':
        if (next == '=') {
            pos++;
            kind = WC_TOK_CARET_EQ;
        } else {
            kind = WC_TOK_CARET;
        }
        break;

    default:
        lex->pos = pos;
        if (lex->diags != nullptr) {
            wc_diag_emit(lex->diags, WC_DIAG_ERROR, "W0004",
                         (WcSpan){lex->file_id, (u32)start, (u32)pos},
                         "unexpected character '%c' (0x%02x)", c, (unsigned)(u8)c);
        }
        return make_tok(lex, WC_TOK_INVALID, start, pos, newline_before);
    }

    lex->pos = pos;
    return make_tok(lex, kind, start, pos, newline_before);
}

WcTokenList wc_lexer_tokenize_all(const WcSourceFile *file, WcDiagEngine *diags) {
    WcLexer lex;
    wc_lexer_init(&lex, file, diags);
    WcTokenList list = {.data = nullptr, .len = 0, .cap = 0};
    WC_VEC_RESERVE(&list, file->content.len / 4 + 16);
    for (;;) {
        WcToken tok = wc_lexer_next(&lex);
        WC_VEC_PUSH(&list, tok);
        if (tok.kind == WC_TOK_EOF) {
            break;
        }
    }
    return list;
}

void wc_token_list_free(WcTokenList *list) {
    WC_VEC_FREE(list);
}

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
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || ((u8)c >= 0x80);
}

static inline bool is_digit(char c) {
    return c >= '0' && c <= '9';
}

static inline bool is_hex_digit(char c) {
    return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static inline bool is_alnum(char c) {
    return is_alpha(c) || is_digit(c);
}

static inline char peek(const WcLexer *lex, usize offset) {
    if (lex->pos + offset >= lex->len) {
        return '\0';
    }
    return lex->src[lex->pos + offset];
}

static inline bool at_end(const WcLexer *lex) {
    return lex->pos >= lex->len;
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
    typedef struct KwEntry {
        WcStr name;
        WcTokenKind kind;
    } KwEntry;

#define KW(lit, tok) {{.data = (lit), .len = sizeof(lit) - 1}, (tok)}
    static const KwEntry KEYWORDS[] = {
        KW("import", WC_TOK_KW_IMPORT),
        KW("pub", WC_TOK_KW_PUB),
        KW("fn", WC_TOK_KW_FN),
        KW("impl", WC_TOK_KW_IMPL),
        KW("self", WC_TOK_KW_SELF),
        KW("var", WC_TOK_KW_VAR),
        KW("mut", WC_TOK_KW_MUT),
        KW("const", WC_TOK_KW_CONST),
        KW("struct", WC_TOK_KW_STRUCT),
        KW("enum", WC_TOK_KW_ENUM),
        KW("trait", WC_TOK_KW_TRAIT),
        KW("type", WC_TOK_KW_TYPE),
        KW("if", WC_TOK_KW_IF),
        KW("else", WC_TOK_KW_ELSE),
        KW("match", WC_TOK_KW_MATCH),
        KW("for", WC_TOK_KW_FOR),
        KW("in", WC_TOK_KW_IN),
        KW("while", WC_TOK_KW_WHILE),
        KW("loop", WC_TOK_KW_LOOP),
        KW("break", WC_TOK_KW_BREAK),
        KW("continue", WC_TOK_KW_CONTINUE),
        KW("return", WC_TOK_KW_RETURN),
        KW("defer", WC_TOK_KW_DEFER),
        KW("errdefer", WC_TOK_KW_ERRDEFER),
        KW("catch", WC_TOK_KW_CATCH),
        KW("ok", WC_TOK_KW_OK),
        KW("err", WC_TOK_KW_ERR),
        KW("none", WC_TOK_KW_NONE),
        KW("true", WC_TOK_KW_TRUE),
        KW("false", WC_TOK_KW_FALSE),
        KW("as", WC_TOK_KW_AS),
        KW("unsafe", WC_TOK_KW_UNSAFE),
        KW("extern", WC_TOK_KW_EXTERN),
        KW("uninit", WC_TOK_KW_UNINIT),
        KW("test", WC_TOK_KW_TEST),
    };
#undef KW

    for (usize i = 0; i < WC_ARRAY_LEN(KEYWORDS); i++) {
        if (wc_str_eq(s, KEYWORDS[i].name)) {
            return KEYWORDS[i].kind;
        }
    }
    return WC_TOK_IDENT;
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
    while (!at_end(lex)) {
        char c = peek(lex, 0);
        if (c == '\\') {
            lex->pos++;
            if (!at_end(lex)) {
                lex->pos++;
            }
            continue;
        }
        if (c == '"') {
            lex->pos++;
            return make_tok(lex, is_continuation ? WC_TOK_STR_END : WC_TOK_STRING, tok_start,
                            lex->pos, newline_before);
        }
        if (c == '{') {
            if (peek(lex, 1) == '{') {
                // Escaped literal brace "{{"
                lex->pos += 2;
                continue;
            }
            lex->pos++; // consume '{'
            if (lex->interp_depth < WC_LEXER_MAX_INTERP_DEPTH) {
                lex->interp_brace_depth[lex->interp_depth++] = 0;
            } else if (lex->diags != nullptr) {
                wc_diag_emit(lex->diags, WC_DIAG_ERROR, "W0005",
                             (WcSpan){lex->file_id, (u32)tok_start, (u32)lex->pos},
                             "string interpolation nesting exceeds maximum depth (%d)",
                             WC_LEXER_MAX_INTERP_DEPTH);
            }
            return make_tok(lex, is_continuation ? WC_TOK_STR_MID : WC_TOK_STR_START, tok_start,
                            lex->pos, newline_before);
        }
        if (c == '}' && peek(lex, 1) == '}') {
            // Escaped literal brace "}}"
            lex->pos += 2;
            continue;
        }
        if (c == '\n') {
            if (lex->diags != nullptr) {
                wc_diag_emit(lex->diags, WC_DIAG_ERROR, "W0002",
                             (WcSpan){lex->file_id, (u32)tok_start, (u32)lex->pos},
                             "unterminated string literal");
            }
            return make_tok(lex, WC_TOK_INVALID, tok_start, lex->pos, newline_before);
        }
        lex->pos++;
    }

    if (lex->diags != nullptr) {
        wc_diag_emit(lex->diags, WC_DIAG_ERROR, "W0002",
                     (WcSpan){lex->file_id, (u32)tok_start, (u32)lex->pos},
                     "unterminated string literal at end of file");
    }
    return make_tok(lex, WC_TOK_INVALID, tok_start, lex->pos, newline_before);
}

static WcToken lex_number(WcLexer *lex, bool newline_before) {
    usize start = lex->pos;
    bool is_float = false;

    if (peek(lex, 0) == '0' && (peek(lex, 1) == 'x' || peek(lex, 1) == 'X')) {
        lex->pos += 2;
        while (is_hex_digit(peek(lex, 0)) || peek(lex, 0) == '_') {
            lex->pos++;
        }
        return make_tok(lex, WC_TOK_INT, start, lex->pos, newline_before);
    }
    if (peek(lex, 0) == '0' && (peek(lex, 1) == 'b' || peek(lex, 1) == 'B')) {
        lex->pos += 2;
        while (peek(lex, 0) == '0' || peek(lex, 0) == '1' || peek(lex, 0) == '_') {
            lex->pos++;
        }
        return make_tok(lex, WC_TOK_INT, start, lex->pos, newline_before);
    }
    if (peek(lex, 0) == '0' && (peek(lex, 1) == 'o' || peek(lex, 1) == 'O')) {
        lex->pos += 2;
        while ((peek(lex, 0) >= '0' && peek(lex, 0) <= '7') || peek(lex, 0) == '_') {
            lex->pos++;
        }
        return make_tok(lex, WC_TOK_INT, start, lex->pos, newline_before);
    }

    while (is_digit(peek(lex, 0)) || peek(lex, 0) == '_') {
        lex->pos++;
    }
    // Only consume '.' as float decimal if followed by a digit (avoids consuming '..' or '.method()')
    if (peek(lex, 0) == '.' && is_digit(peek(lex, 1))) {
        is_float = true;
        lex->pos++;
        while (is_digit(peek(lex, 0)) || peek(lex, 0) == '_') {
            lex->pos++;
        }
    }
    if (peek(lex, 0) == 'e' || peek(lex, 0) == 'E') {
        is_float = true;
        lex->pos++;
        if (peek(lex, 0) == '+' || peek(lex, 0) == '-') {
            lex->pos++;
        }
        while (is_digit(peek(lex, 0)) || peek(lex, 0) == '_') {
            lex->pos++;
        }
    }

    return make_tok(lex, is_float ? WC_TOK_FLOAT : WC_TOK_INT, start, lex->pos, newline_before);
}

WcToken wc_lexer_next(WcLexer *lex) {
    bool newline_before = false;

    // Skip whitespace & non-doc comments
    for (;;) {
        while (!at_end(lex)) {
            char c = peek(lex, 0);
            if (c == ' ' || c == '\t' || c == '\r') {
                lex->pos++;
            } else if (c == '\n') {
                newline_before = true;
                lex->pos++;
            } else {
                break;
            }
        }

        if (peek(lex, 0) == '/' && peek(lex, 1) == '/') {
            // Doc comment `///` (not `////`)
            if (peek(lex, 2) == '/' && peek(lex, 3) != '/') {
                usize start = lex->pos;
                lex->pos += 3;
                while (!at_end(lex) && peek(lex, 0) != '\n') {
                    lex->pos++;
                }
                usize end = lex->pos;
                if (end > start && lex->src[end - 1] == '\r') {
                    end--;
                }
                return make_tok(lex, WC_TOK_DOC_COMMENT, start, end, newline_before);
            }
            // Regular line comment
            lex->pos += 2;
            while (!at_end(lex) && peek(lex, 0) != '\n') {
                lex->pos++;
            }
            continue;
        }

        if (peek(lex, 0) == '/' && peek(lex, 1) == '*') {
            usize start = lex->pos;
            lex->pos += 2;
            u32 depth = 1;
            while (!at_end(lex) && depth > 0) {
                if (peek(lex, 0) == '/' && peek(lex, 1) == '*') {
                    depth++;
                    lex->pos += 2;
                } else if (peek(lex, 0) == '*' && peek(lex, 1) == '/') {
                    depth--;
                    lex->pos += 2;
                } else {
                    if (peek(lex, 0) == '\n') {
                        newline_before = true;
                    }
                    lex->pos++;
                }
            }
            if (depth > 0 && lex->diags != nullptr) {
                wc_diag_emit(lex->diags, WC_DIAG_ERROR, "W0001",
                             (WcSpan){lex->file_id, (u32)start, (u32)lex->pos},
                             "unterminated block comment");
            }
            continue;
        }

        break;
    }

    if (at_end(lex)) {
        return make_tok(lex, WC_TOK_EOF, lex->pos, lex->pos, newline_before);
    }

    usize start = lex->pos;
    char c = peek(lex, 0);

    // Identifiers and keywords
    if (is_alpha(c)) {
        lex->pos++;
        while (is_alnum(peek(lex, 0))) {
            lex->pos++;
        }
        WcStr text = (WcStr){.data = lex->src + start, .len = lex->pos - start};
        WcTokenKind kind = lookup_keyword(text);
        return make_tok(lex, kind, start, lex->pos, newline_before);
    }

    // Numbers
    if (is_digit(c)) {
        return lex_number(lex, newline_before);
    }

    // Double-quoted strings (with interpolation)
    if (c == '"') {
        lex->pos++;
        return lex_string_segment(lex, start, false, newline_before);
    }

    // Raw strings (`...`)
    if (c == '`') {
        lex->pos++;
        while (!at_end(lex) && peek(lex, 0) != '`') {
            lex->pos++;
        }
        if (at_end(lex)) {
            if (lex->diags != nullptr) {
                wc_diag_emit(lex->diags, WC_DIAG_ERROR, "W0002",
                             (WcSpan){lex->file_id, (u32)start, (u32)lex->pos},
                             "unterminated raw string literal");
            }
            return make_tok(lex, WC_TOK_INVALID, start, lex->pos, newline_before);
        }
        lex->pos++;
        return make_tok(lex, WC_TOK_RAW_STRING, start, lex->pos, newline_before);
    }

    // Char literals
    if (c == '\'') {
        lex->pos++;
        if (peek(lex, 0) == '\\') {
            lex->pos++;
            if (!at_end(lex)) {
                lex->pos++;
                if (lex->src[lex->pos - 1] == 'u' && peek(lex, 0) == '{') {
                    while (!at_end(lex) && peek(lex, 0) != '}' && peek(lex, 0) != '\n') {
                        lex->pos++;
                    }
                    if (peek(lex, 0) == '}') {
                        lex->pos++;
                    }
                } else if (lex->src[lex->pos - 1] == 'x') {
                    if (is_hex_digit(peek(lex, 0))) lex->pos++;
                    if (is_hex_digit(peek(lex, 0))) lex->pos++;
                }
            }
        } else if (!at_end(lex) && peek(lex, 0) != '\'' && peek(lex, 0) != '\n') {
            // Advance one UTF-8 scalar
            u8 lead = (u8)peek(lex, 0);
            lex->pos++;
            if ((lead & 0xE0) == 0xC0 && !at_end(lex)) lex->pos++;
            else if ((lead & 0xF0) == 0xE0 && lex->pos + 1 < lex->len) lex->pos += 2;
            else if ((lead & 0xF8) == 0xF0 && lex->pos + 2 < lex->len) lex->pos += 3;
        }
        if (peek(lex, 0) == '\'') {
            lex->pos++;
            return make_tok(lex, WC_TOK_CHAR, start, lex->pos, newline_before);
        }
        if (lex->diags != nullptr) {
            wc_diag_emit(lex->diags, WC_DIAG_ERROR, "W0003",
                         (WcSpan){lex->file_id, (u32)start, (u32)lex->pos},
                         "unterminated character literal");
        }
        return make_tok(lex, WC_TOK_INVALID, start, lex->pos, newline_before);
    }

    // Track brace nesting inside string interpolations
    if (c == '{') {
        lex->pos++;
        if (lex->interp_depth > 0) {
            lex->interp_brace_depth[lex->interp_depth - 1]++;
        }
        return make_tok(lex, WC_TOK_LBRACE, start, lex->pos, newline_before);
    }

    if (c == '}') {
        lex->pos++;
        if (lex->interp_depth > 0) {
            if (lex->interp_brace_depth[lex->interp_depth - 1] == 0) {
                // Closing brace ends this interpolation expression; resume lexing string!
                lex->interp_depth--;
                return lex_string_segment(lex, start, true, newline_before);
            }
            lex->interp_brace_depth[lex->interp_depth - 1]--;
        }
        return make_tok(lex, WC_TOK_RBRACE, start, lex->pos, newline_before);
    }

    // Operators and punctuation
    lex->pos++;
    switch (c) {
    case '(': return make_tok(lex, WC_TOK_LPAREN, start, lex->pos, newline_before);
    case ')': return make_tok(lex, WC_TOK_RPAREN, start, lex->pos, newline_before);
    case '[': return make_tok(lex, WC_TOK_LBRACKET, start, lex->pos, newline_before);
    case ']': return make_tok(lex, WC_TOK_RBRACKET, start, lex->pos, newline_before);
    case ',': return make_tok(lex, WC_TOK_COMMA, start, lex->pos, newline_before);
    case ';': return make_tok(lex, WC_TOK_SEMI, start, lex->pos, newline_before);
    case '?': return make_tok(lex, WC_TOK_QUESTION, start, lex->pos, newline_before);
    case '@': return make_tok(lex, WC_TOK_AT, start, lex->pos, newline_before);
    case '~': return make_tok(lex, WC_TOK_TILDE, start, lex->pos, newline_before);

    case ':':
        if (peek(lex, 0) == ':') {
            lex->pos++;
            return make_tok(lex, WC_TOK_COLON2, start, lex->pos, newline_before);
        }
        return make_tok(lex, WC_TOK_COLON, start, lex->pos, newline_before);

    case '.':
        if (peek(lex, 0) == '.') {
            lex->pos++;
            if (peek(lex, 0) == '=') {
                lex->pos++;
                return make_tok(lex, WC_TOK_DOT2_EQ, start, lex->pos, newline_before);
            }
            return make_tok(lex, WC_TOK_DOT2, start, lex->pos, newline_before);
        }
        return make_tok(lex, WC_TOK_DOT, start, lex->pos, newline_before);

    case '+':
        if (peek(lex, 0) == '%') {
            lex->pos++;
            return make_tok(lex, WC_TOK_PLUS_PCT, start, lex->pos, newline_before);
        }
        if (peek(lex, 0) == '=') {
            lex->pos++;
            return make_tok(lex, WC_TOK_PLUS_EQ, start, lex->pos, newline_before);
        }
        return make_tok(lex, WC_TOK_PLUS, start, lex->pos, newline_before);

    case '-':
        if (peek(lex, 0) == '>') {
            lex->pos++;
            return make_tok(lex, WC_TOK_ARROW, start, lex->pos, newline_before);
        }
        if (peek(lex, 0) == '%') {
            lex->pos++;
            return make_tok(lex, WC_TOK_MINUS_PCT, start, lex->pos, newline_before);
        }
        if (peek(lex, 0) == '=') {
            lex->pos++;
            return make_tok(lex, WC_TOK_MINUS_EQ, start, lex->pos, newline_before);
        }
        return make_tok(lex, WC_TOK_MINUS, start, lex->pos, newline_before);

    case '*':
        if (peek(lex, 0) == '%') {
            lex->pos++;
            return make_tok(lex, WC_TOK_STAR_PCT, start, lex->pos, newline_before);
        }
        if (peek(lex, 0) == '=') {
            lex->pos++;
            return make_tok(lex, WC_TOK_STAR_EQ, start, lex->pos, newline_before);
        }
        return make_tok(lex, WC_TOK_STAR, start, lex->pos, newline_before);

    case '/':
        if (peek(lex, 0) == '=') {
            lex->pos++;
            return make_tok(lex, WC_TOK_SLASH_EQ, start, lex->pos, newline_before);
        }
        return make_tok(lex, WC_TOK_SLASH, start, lex->pos, newline_before);

    case '%':
        if (peek(lex, 0) == '=') {
            lex->pos++;
            return make_tok(lex, WC_TOK_PERCENT_EQ, start, lex->pos, newline_before);
        }
        return make_tok(lex, WC_TOK_PERCENT, start, lex->pos, newline_before);

    case '=':
        if (peek(lex, 0) == '=') {
            lex->pos++;
            return make_tok(lex, WC_TOK_EQ2, start, lex->pos, newline_before);
        }
        if (peek(lex, 0) == '>') {
            lex->pos++;
            return make_tok(lex, WC_TOK_FAT_ARROW, start, lex->pos, newline_before);
        }
        return make_tok(lex, WC_TOK_EQ, start, lex->pos, newline_before);

    case '!':
        if (peek(lex, 0) == '=') {
            lex->pos++;
            return make_tok(lex, WC_TOK_BANG_EQ, start, lex->pos, newline_before);
        }
        return make_tok(lex, WC_TOK_BANG, start, lex->pos, newline_before);

    case '<':
        if (peek(lex, 0) == '<') {
            lex->pos++;
            if (peek(lex, 0) == '=') {
                lex->pos++;
                return make_tok(lex, WC_TOK_SHL_EQ, start, lex->pos, newline_before);
            }
            return make_tok(lex, WC_TOK_SHL, start, lex->pos, newline_before);
        }
        if (peek(lex, 0) == '=') {
            lex->pos++;
            return make_tok(lex, WC_TOK_LT_EQ, start, lex->pos, newline_before);
        }
        return make_tok(lex, WC_TOK_LT, start, lex->pos, newline_before);

    case '>':
        if (peek(lex, 0) == '>') {
            lex->pos++;
            if (peek(lex, 0) == '=') {
                lex->pos++;
                return make_tok(lex, WC_TOK_SHR_EQ, start, lex->pos, newline_before);
            }
            return make_tok(lex, WC_TOK_SHR, start, lex->pos, newline_before);
        }
        if (peek(lex, 0) == '=') {
            lex->pos++;
            return make_tok(lex, WC_TOK_GT_EQ, start, lex->pos, newline_before);
        }
        return make_tok(lex, WC_TOK_GT, start, lex->pos, newline_before);

    case '&':
        if (peek(lex, 0) == '&') {
            lex->pos++;
            return make_tok(lex, WC_TOK_AMP2, start, lex->pos, newline_before);
        }
        if (peek(lex, 0) == '=') {
            lex->pos++;
            return make_tok(lex, WC_TOK_AMP_EQ, start, lex->pos, newline_before);
        }
        return make_tok(lex, WC_TOK_AMP, start, lex->pos, newline_before);

    case '|':
        if (peek(lex, 0) == '|') {
            lex->pos++;
            return make_tok(lex, WC_TOK_PIPE2, start, lex->pos, newline_before);
        }
        if (peek(lex, 0) == '=') {
            lex->pos++;
            return make_tok(lex, WC_TOK_PIPE_EQ, start, lex->pos, newline_before);
        }
        return make_tok(lex, WC_TOK_PIPE, start, lex->pos, newline_before);

    case '^':
        if (peek(lex, 0) == '=') {
            lex->pos++;
            return make_tok(lex, WC_TOK_CARET_EQ, start, lex->pos, newline_before);
        }
        return make_tok(lex, WC_TOK_CARET, start, lex->pos, newline_before);

    default:
        if (lex->diags != nullptr) {
            wc_diag_emit(lex->diags, WC_DIAG_ERROR, "W0004",
                         (WcSpan){lex->file_id, (u32)start, (u32)lex->pos},
                         "unexpected character '%c' (0x%02x)", c, (unsigned)(u8)c);
        }
        return make_tok(lex, WC_TOK_INVALID, start, lex->pos, newline_before);
    }
}

WcTokenList wc_lexer_tokenize_all(const WcSourceFile *file, WcDiagEngine *diags) {
    WcLexer lex;
    wc_lexer_init(&lex, file, diags);
    WcTokenList list = {.data = nullptr, .len = 0, .cap = 0};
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

#include "core/arena.h"
#include "core/common.h"
#include "core/fs.h"
#include "diag/diag.h"
#include "ast/ast.h"
#include "fmt/fmt.h"
#include "lex/lexer.h"
#include "parse/parser.h"
#include "sema/sema.h"

static void print_usage(void) {
    printf("wc %s - The W programming language compiler\n\n", WC_VERSION);
    printf("Usage:\n");
    printf("  wc --version\n");
    printf("  wc lex   <file.w> [--format=human|json]\n");
    printf("  wc parse <file.w> [--format=json]\n");
    printf("  wc check <file.w> [--format=human|json]\n");
    printf("  wc fmt   <file.w> [--write | --check]\n");
}

static bool parse_format_arg(int argc, char **argv, int start_idx, bool *out_json) {
    *out_json = false;
    for (int i = start_idx; i < argc; i++) {
        if (strcmp(argv[i], "--format=json") == 0 || strcmp(argv[i], "--json") == 0) {
            *out_json = true;
        } else if (strcmp(argv[i], "--format=human") == 0) {
            *out_json = false;
        } else {
            fprintf(stderr, "wc: unknown option '%s'\n", argv[i]);
            return false;
        }
    }
    return true;
}

static int cmd_lex(const char *path, bool json) {
    WcSourceMgr sources;
    wc_source_mgr_init(&sources);
    u32 file_id = 0;
    if (!wc_source_mgr_load(&sources, path, &file_id)) {
        fprintf(stderr, "wc: failed to read file '%s'\n", path);
        wc_source_mgr_free(&sources);
        return 1;
    }

    WcDiagEngine diags;
    wc_diag_init(&diags, &sources);
    const WcSourceFile *file = wc_source_mgr_get(&sources, file_id);
    WcTokenList tokens = wc_lexer_tokenize_all(file, &diags);

    WcBuf out;
    wc_buf_init(&out);
    if (json) {
        wc_buf_push_cstr(&out, "{\"tokens\":[");
        for (usize i = 0; i < tokens.len; i++) {
            if (i > 0) wc_buf_push_char(&out, ',');
            const WcToken *t = &tokens.data[i];
            WcLoc loc = wc_source_file_loc(file, t->span.start);
            wc_buf_push_cstr(&out, "{\"kind\":");
            wc_buf_push_json_str(&out, wc_str_from_cstr(wc_token_kind_name(t->kind)));
            wc_buf_push_cstr(&out, ",\"text\":");
            wc_buf_push_json_str(&out, t->text);
            wc_buf_printf(&out, ",\"newline_before\":%s,\"start\":%u,\"end\":%u,\"line\":%u,\"col\":%u}",
                          t->newline_before ? "true" : "false", t->span.start, t->span.end,
                          loc.line, loc.col);
        }
        wc_buf_push_cstr(&out, "],\"diagnostics\":");
        wc_diag_render_json(&diags, &out);
        wc_buf_push_cstr(&out, "}\n");
    } else {
        for (usize i = 0; i < tokens.len; i++) {
            const WcToken *t = &tokens.data[i];
            WcLoc loc = wc_source_file_loc(file, t->span.start);
            wc_buf_printf(&out, "%4u:%-3u  %-14s  ", loc.line, loc.col,
                          wc_token_kind_name(t->kind));
            wc_buf_push_json_str(&out, t->text);
            wc_buf_push_char(&out, '\n');
        }
        if (diags.count > 0) {
            wc_buf_push_char(&out, '\n');
            wc_diag_render_human(&diags, &out);
        }
    }

    fwrite(out.data, 1, out.len, stdout);
    int exit_code = diags.error_count > 0 ? 1 : 0;

    wc_buf_free(&out);
    wc_token_list_free(&tokens);
    wc_diag_free(&diags);
    wc_source_mgr_free(&sources);
    return exit_code;
}

static int cmd_parse(const char *path) {
    WcSourceMgr sources;
    wc_source_mgr_init(&sources);
    u32 file_id = 0;
    if (!wc_source_mgr_load(&sources, path, &file_id)) {
        fprintf(stderr, "wc: failed to read file '%s'\n", path);
        wc_source_mgr_free(&sources);
        return 1;
    }

    WcArena ast_arena;
    wc_arena_init(&ast_arena, 64 * 1024);
    WcDiagEngine diags;
    wc_diag_init(&diags, &sources);

    const WcSourceFile *file = wc_source_mgr_get(&sources, file_id);
    WcModule *mod = wc_parse_file(&ast_arena, file, &diags);

    WcBuf out;
    wc_buf_init(&out);
    wc_buf_push_cstr(&out, "{\"ast\":");
    wc_ast_render_json(mod, &sources, &out);
    wc_buf_push_cstr(&out, ",\"diagnostics\":");
    wc_diag_render_json(&diags, &out);
    wc_buf_push_cstr(&out, "}\n");
    fwrite(out.data, 1, out.len, stdout);

    int exit_code = diags.error_count > 0 ? 1 : 0;
    wc_buf_free(&out);
    wc_diag_free(&diags);
    wc_arena_free(&ast_arena);
    wc_source_mgr_free(&sources);
    return exit_code;
}

static int cmd_check(const char *path, bool json) {
    WcSourceMgr sources;
    wc_source_mgr_init(&sources);
    u32 file_id = 0;
    if (!wc_source_mgr_load(&sources, path, &file_id)) {
        fprintf(stderr, "wc: failed to read file '%s'\n", path);
        wc_source_mgr_free(&sources);
        return 1;
    }

    WcArena ast_arena;
    wc_arena_init(&ast_arena, 64 * 1024);
    WcDiagEngine diags;
    wc_diag_init(&diags, &sources);

    const WcSourceFile *file = wc_source_mgr_get(&sources, file_id);
    WcModule *mod = wc_parse_file(&ast_arena, file, &diags);
    if (diags.error_count == 0) {
        WcSemaCtx sema;
        wc_sema_init(&sema, &sources, &diags);
        (void)wc_sema_check_module(&sema, mod);
        wc_sema_free(&sema);
    }

    WcBuf out;
    wc_buf_init(&out);
    if (json) {
        wc_buf_printf(&out, "{\"ok\":%s,\"errors\":%zu,\"warnings\":%zu,\"diagnostics\":",
                      diags.error_count == 0 ? "true" : "false", diags.error_count,
                      diags.warning_count);
        wc_diag_render_json(&diags, &out);
        wc_buf_push_cstr(&out, "}\n");
        fwrite(out.data, 1, out.len, stdout);
    } else if (diags.count > 0) {
        wc_diag_render_human(&diags, &out);
        fwrite(out.data, 1, out.len, stderr);
    }

    int exit_code = diags.error_count > 0 ? 1 : 0;
    wc_buf_free(&out);
    wc_diag_free(&diags);
    wc_arena_free(&ast_arena);
    wc_source_mgr_free(&sources);
    return exit_code;
}

static int cmd_fmt(const char *path, bool write_in_place, bool check_only) {
    WcSourceMgr sources;
    wc_source_mgr_init(&sources);
    u32 file_id = 0;
    if (!wc_source_mgr_load(&sources, path, &file_id)) {
        fprintf(stderr, "wc: failed to read file '%s'\n", path);
        wc_source_mgr_free(&sources);
        return 1;
    }

    WcArena ast_arena;
    wc_arena_init(&ast_arena, 64 * 1024);
    WcDiagEngine diags;
    wc_diag_init(&diags, &sources);

    const WcSourceFile *file = wc_source_mgr_get(&sources, file_id);
    WcModule *mod = wc_parse_file(&ast_arena, file, &diags);

    if (diags.error_count > 0) {
        WcBuf err_out;
        wc_buf_init(&err_out);
        wc_diag_render_human(&diags, &err_out);
        fwrite(err_out.data, 1, err_out.len, stderr);
        wc_buf_free(&err_out);
        wc_diag_free(&diags);
        wc_arena_free(&ast_arena);
        wc_source_mgr_free(&sources);
        return 1;
    }

    WcBuf formatted;
    wc_buf_init(&formatted);
    wc_fmt_module(mod, &formatted);

    int exit_code = 0;
    if (check_only) {
        if (!wc_str_eq(wc_buf_as_str(&formatted), file->content)) {
            fprintf(stderr, "wc fmt: '%s' is not formatted\n", path);
            exit_code = 1;
        }
    } else if (write_in_place) {
        if (!wc_write_file(path, formatted.data, formatted.len)) {
            fprintf(stderr, "wc fmt: failed to write '%s'\n", path);
            exit_code = 1;
        }
    } else {
        fwrite(formatted.data, 1, formatted.len, stdout);
    }

    wc_buf_free(&formatted);
    wc_diag_free(&diags);
    wc_arena_free(&ast_arena);
    wc_source_mgr_free(&sources);
    return exit_code;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        print_usage();
        return 0;
    }

    const char *cmd = argv[1];
    if (strcmp(cmd, "--version") == 0 || strcmp(cmd, "-V") == 0 || strcmp(cmd, "version") == 0) {
        printf("wc %s\n", WC_VERSION);
        return 0;
    }
    if (strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0 || strcmp(cmd, "help") == 0) {
        print_usage();
        return 0;
    }

    if (strcmp(cmd, "lex") == 0) {
        if (argc < 3) {
            fprintf(stderr, "wc lex: missing input file\n");
            return 1;
        }
        bool json = false;
        if (!parse_format_arg(argc, argv, 3, &json)) {
            return 1;
        }
        return cmd_lex(argv[2], json);
    }

    if (strcmp(cmd, "parse") == 0) {
        if (argc < 3) {
            fprintf(stderr, "wc parse: missing input file\n");
            return 1;
        }
        bool json = true;
        if (argc > 3 && !parse_format_arg(argc, argv, 3, &json)) {
            return 1;
        }
        return cmd_parse(argv[2]);
    }

    if (strcmp(cmd, "check") == 0) {
        if (argc < 3) {
            fprintf(stderr, "wc check: missing input file\n");
            return 1;
        }
        bool json = false;
        if (!parse_format_arg(argc, argv, 3, &json)) {
            return 1;
        }
        return cmd_check(argv[2], json);
    }

    if (strcmp(cmd, "fmt") == 0) {
        if (argc < 3) {
            fprintf(stderr, "wc fmt: missing input file\n");
            return 1;
        }
        bool write_in_place = false;
        bool check_only = false;
        for (int i = 3; i < argc; i++) {
            if (strcmp(argv[i], "--write") == 0 || strcmp(argv[i], "-w") == 0) {
                write_in_place = true;
            } else if (strcmp(argv[i], "--check") == 0) {
                check_only = true;
            } else {
                fprintf(stderr, "wc fmt: unknown option '%s'\n", argv[i]);
                return 1;
            }
        }
        return cmd_fmt(argv[2], write_in_place, check_only);
    }

    fprintf(stderr, "wc: unknown command '%s'\n\n", cmd);
    print_usage();
    return 1;
}

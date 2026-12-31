#include "ast/ast.h"
#include "core/arena.h"
#include "core/common.h"
#include "core/fs.h"
#include "diag/diag.h"
#include "fmt/fmt.h"
#include "gen/c23.h"
#include "ir/wir.h"
#include "lex/lexer.h"
#include "parse/parser.h"
#include "query/db.h"
#include "query/serve.h"
#include "sema/sema.h"

#ifdef _WIN32
#include <direct.h>
#define WC_EXE_EXT ".exe"
#define WC_MKDIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define WC_EXE_EXT ""
#define WC_MKDIR(p) mkdir((p), 0755)
#endif

static const char *get_std_dir(void) {
    const char *env = getenv("WC_STD_DIR");
    if (env != nullptr && env[0] != '\0') {
        return env;
    }
#ifdef WC_STD_DIR
    return WC_STD_DIR;
#else
    return "std";
#endif
}

static void print_usage(void) {
    printf("wc %s - The W programming language compiler\n\n", WC_VERSION);
    printf("Usage:\n");
    printf("  wc --version\n");
    printf("  wc lex     <file.w> [--format=human|json]\n");
    printf("  wc parse   <file.w> [--format=json]\n");
    printf("  wc check   <file.w> [--format=human|json]\n");
    printf("  wc fmt     <file.w> [--write | --check]\n");
    printf("  wc emit-ir <file.w>\n");
    printf("  wc emit-c  <file.w> [--no-line]\n");
    printf("  wc build   <file.w> [-o <output>] [--release | -O0..-O3]\n");
    printf("  wc run     <file.w> [--release | -O0..-O3]\n");
    printf("  wc test    <file.w> [--release | -O0..-O3]\n");
    printf("  wc query   index   <file.w> [--cache <path>]\n");
    printf("  wc query   symbol  <file.w> <DefName>\n");
    printf("  wc query   slice   <file.w> <DefName>\n");
    printf("  wc query   inspect <file.w> <offset | line:col>\n");
    printf("  wc query   impact  <file.w> [--cache <path>] [--proposed <new.w>]\n");
    printf("  wc serve   (persistent LSP + wc/agent JSON-RPC 2.0 server on stdio)\n");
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

typedef enum CompileMode : u8 {
    MODE_EMIT_IR,
    MODE_EMIT_C,
    MODE_BUILD,
    MODE_RUN,
    MODE_TEST,
} CompileMode;

static int exec_native_binary(WcStr exe_path) {
    WcBuf run_cmd;
    wc_buf_init(&run_cmd);
#ifdef _WIN32
    wc_buf_push_char(&run_cmd, '"');
    for (usize ci = 0; ci < exe_path.len; ci++) {
        char ch = exe_path.data[ci] == '/' ? '\\' : exe_path.data[ci];
        wc_buf_push_char(&run_cmd, ch);
    }
    wc_buf_push_char(&run_cmd, '"');
#else
    wc_buf_printf(&run_cmd, "\"%.*s\"", (int)exe_path.len, exe_path.data);
#endif
    int rc = system(wc_buf_cstr(&run_cmd));
    wc_buf_free(&run_cmd);
    return rc;
}

static int cmd_compile(const char *path, CompileMode mode, const char *out_path, bool emit_lines,
                       int opt_level) {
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
    WcModule *ast_mod = wc_parse_file(&ast_arena, file, &diags);
    int exit_code = 0;

    if (diags.error_count == 0) {
        WcSemaCtx sema;
        wc_sema_init(&sema, &sources, &diags);
        WcSemModule *sem_mod = wc_sema_check_module(&sema, ast_mod);

        if (diags.error_count == 0) {
            WcWirModule *wir = wc_wir_lower(&sema, sem_mod);
            if (!wc_wir_verify(wir, &diags)) {
                exit_code = 1;
            } else if (mode == MODE_EMIT_IR) {
                WcBuf out;
                wc_buf_init(&out);
                wc_wir_print(wir, &out);
                fwrite(out.data, 1, out.len, stdout);
                wc_buf_free(&out);
            } else {
                WcBuf c_src;
                wc_buf_init(&c_src);
                wc_c23_emit(wir,
                            (WcC23Options){
                                .emit_line_directives = emit_lines,
                                .emit_test_runner = (mode == MODE_TEST),
                            },
                            &c_src);

                if (mode == MODE_EMIT_C) {
                    fwrite(c_src.data, 1, c_src.len, stdout);
                } else {
                    WcBuf exe_buf, c_path_buf;
                    wc_buf_init(&exe_buf);
                    wc_buf_init(&c_path_buf);

                    if (out_path != nullptr) {
                        wc_buf_push_cstr(&exe_buf, out_path);
                    } else {
                        usize len = strlen(path);
                        if (len > 2 && strcmp(path + len - 2, ".w") == 0) {
                            wc_buf_push_bytes(&exe_buf, path, len - 2);
                        } else {
                            wc_buf_push_cstr(&exe_buf, path);
                        }
                        if (mode == MODE_RUN) {
                            wc_buf_push_cstr(&exe_buf, ".wc_run_tmp");
                        } else if (mode == MODE_TEST) {
                            wc_buf_push_cstr(&exe_buf, ".wc_test_tmp");
                        }
                        wc_buf_push_cstr(&exe_buf, WC_EXE_EXT);
                    }

                    wc_buf_printf(&c_path_buf, "%s.c", wc_buf_cstr(&exe_buf));
                    if (!wc_write_file(wc_buf_cstr(&c_path_buf), c_src.data, c_src.len)) {
                        fprintf(stderr, "wc: failed to write generated C file '%s'\n",
                                wc_buf_cstr(&c_path_buf));
                        exit_code = 1;
                    } else if (!wc_c23_compile_exe(wc_buf_cstr(&c_path_buf), wc_buf_cstr(&exe_buf),
                                                   get_std_dir(), opt_level)) {
                        fprintf(stderr, "wc: C23 compilation failed\n");
                        exit_code = 1;
                    } else if (mode == MODE_RUN || mode == MODE_TEST) {
                        exit_code = exec_native_binary(wc_buf_as_str(&exe_buf));
                        remove(wc_buf_cstr(&c_path_buf));
                        remove(wc_buf_cstr(&exe_buf));
                    } else {
                        remove(wc_buf_cstr(&c_path_buf));
                    }

                    wc_buf_free(&c_path_buf);
                    wc_buf_free(&exe_buf);
                }
                wc_buf_free(&c_src);
            }
            wc_wir_module_free(wir);
        }
        wc_sema_free(&sema);
    }

    if (diags.count > 0) {
        WcBuf err_out;
        wc_buf_init(&err_out);
        wc_diag_render_human(&diags, &err_out);
        fwrite(err_out.data, 1, err_out.len, stderr);
        wc_buf_free(&err_out);
        if (diags.error_count > 0) exit_code = 1;
    }

    wc_diag_free(&diags);
    wc_arena_free(&ast_arena);
    wc_source_mgr_free(&sources);
    return exit_code;
}

// Order-independent argument parser shared across subcommands.
typedef struct CliOpts {
    const char *input_path;
    const char *out_path;
    bool json;
    bool write_in_place;
    bool check_only;
    bool emit_lines;
    int opt_level;
} CliOpts;

static bool parse_cli_opts(int argc, char **argv, int start, CliOpts *o) {
    *o = (CliOpts){.emit_lines = true, .opt_level = 1};
    for (int i = start; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--format=json") == 0 || strcmp(a, "--json") == 0) {
            o->json = true;
        } else if (strcmp(a, "--format=human") == 0) {
            o->json = false;
        } else if (strcmp(a, "--write") == 0 || strcmp(a, "-w") == 0) {
            o->write_in_place = true;
        } else if (strcmp(a, "--check") == 0) {
            o->check_only = true;
        } else if (strcmp(a, "--no-line") == 0) {
            o->emit_lines = false;
        } else if (strcmp(a, "--release") == 0) {
            o->opt_level = 2;
        } else if (strcmp(a, "-O0") == 0) {
            o->opt_level = 0;
        } else if (strcmp(a, "-O1") == 0) {
            o->opt_level = 1;
        } else if (strcmp(a, "-O2") == 0) {
            o->opt_level = 2;
        } else if (strcmp(a, "-O3") == 0) {
            o->opt_level = 3;
        } else if (strcmp(a, "-o") == 0 && i + 1 < argc) {
            o->out_path = argv[++i];
        } else if (a[0] == '-') {
            fprintf(stderr, "wc: unknown option '%s'\n", a);
            return false;
        } else if (o->input_path == nullptr) {
            o->input_path = a;
        } else {
            fprintf(stderr, "wc: unexpected extra argument '%s'\n", a);
            return false;
        }
    }
    return true;
}

static int cmd_query(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "wc query: expected subcommand (index|symbol|slice|inspect|impact) and file\n");
        return 1;
    }
    const char *sub = argv[2];
    const char *file_path = nullptr;
    const char *target_arg = nullptr;
    const char *cache_path = ".wc-cache/index.json";
    const char *proposed_path = nullptr;

    for (int i = 3; i < argc; i++) {
        const char *a = argv[i];
        if ((strcmp(a, "--cache") == 0 || strcmp(a, "--cache-file") == 0) && i + 1 < argc) {
            cache_path = argv[++i];
        } else if ((strcmp(a, "--proposed") == 0 || strcmp(a, "--patch") == 0) && i + 1 < argc) {
            proposed_path = argv[++i];
        } else if (strcmp(a, "--format=json") == 0 || strcmp(a, "--json") == 0) {
            continue;
        } else if (a[0] == '-') {
            fprintf(stderr, "wc query: unknown option '%s'\n", a);
            return 1;
        } else if (file_path == nullptr) {
            file_path = a;
        } else if (target_arg == nullptr) {
            target_arg = a;
        }
    }

    if (file_path == nullptr) {
        fprintf(stderr, "wc query %s: missing input file\n", sub);
        return 1;
    }

    // Handle `wc query impact`
    if (strcmp(sub, "impact") == 0) {
        WcQueryDb baseline;
        wc_query_db_init(&baseline);
        bool loaded_cache = false;

        if (proposed_path != nullptr && !wc_query_db_load_cache(&baseline, cache_path)) {
            // No cache on disk yet: build baseline from current `file_path`
            WcSourceMgr b_src;
            wc_source_mgr_init(&b_src);
            u32 bfid = 0;
            if (!wc_source_mgr_load(&b_src, file_path, &bfid)) {
                fprintf(stderr, "wc query impact: failed to read '%s'\n", file_path);
                wc_source_mgr_free(&b_src);
                wc_query_db_free(&baseline);
                return 1;
            }
            WcArena ba;
            wc_arena_init(&ba, 64 * 1024);
            WcDiagEngine bd;
            wc_diag_init(&bd, &b_src);
            WcModule *bast = wc_parse_file(&ba, wc_source_mgr_get(&b_src, bfid), &bd);
            WcSemaCtx bs;
            wc_sema_init(&bs, &b_src, &bd);
            (void)wc_sema_check_module(&bs, bast);
            wc_query_db_build(&baseline, &bs);
            wc_sema_free(&bs);
            wc_diag_free(&bd);
            wc_arena_free(&ba);
            wc_source_mgr_free(&b_src);
            loaded_cache = true;
        } else if (proposed_path == nullptr) {
            loaded_cache = wc_query_db_load_cache(&baseline, cache_path);
        } else {
            loaded_cache = true;
        }

        const char *new_src_path = proposed_path != nullptr ? proposed_path : file_path;
        char *new_data = nullptr;
        usize new_len = 0;
        if (!wc_read_file(new_src_path, &new_data, &new_len)) {
            fprintf(stderr, "wc query impact: failed to read '%s'\n", new_src_path);
            wc_query_db_free(&baseline);
            return 1;
        }

        WcBuf out;
        wc_buf_init(&out);
        bool ok = wc_query_speculative_impact(&baseline, file_path,
                                              (WcStr){.data = new_data, .len = new_len}, &out);
        wc_buf_push_char(&out, '\n');
        fwrite(out.data, 1, out.len, stdout);

        free(new_data);
        wc_buf_free(&out);
        wc_query_db_free(&baseline);
        (void)loaded_cache;
        return ok ? 0 : 1;
    }

    // Load, parse, sema-check, and build DB for `index`, `symbol`, `slice`, `inspect`
    WcSourceMgr sources;
    wc_source_mgr_init(&sources);
    u32 fid = 0;
    if (!wc_source_mgr_load(&sources, file_path, &fid)) {
        fprintf(stderr, "wc query: failed to read file '%s'\n", file_path);
        wc_source_mgr_free(&sources);
        return 1;
    }
    const WcSourceFile *sf = wc_source_mgr_get(&sources, fid);

    WcArena ast_arena;
    wc_arena_init(&ast_arena, 64 * 1024);
    WcDiagEngine diags;
    wc_diag_init(&diags, &sources);
    WcModule *ast = wc_parse_file(&ast_arena, sf, &diags);
    WcSemaCtx sema;
    wc_sema_init(&sema, &sources, &diags);
    WcSemModule *smod = wc_sema_check_module(&sema, ast);

    WcQueryDb db;
    wc_query_db_init(&db);
    wc_query_db_build(&db, &sema);

    WcBuf out;
    wc_buf_init(&out);
    int exit_code = 0;

    if (strcmp(sub, "index") == 0) {
        if (strncmp(cache_path, ".wc-cache/", 10) == 0 || strncmp(cache_path, ".wc-cache\\", 10) == 0) {
            (void)WC_MKDIR(".wc-cache");
        }
        (void)wc_query_db_save_cache(&db, cache_path);
        wc_query_render_index_json(&db, &out);
    } else if (strcmp(sub, "symbol") == 0) {
        if (target_arg == nullptr) {
            fprintf(stderr, "wc query symbol: missing symbol name\n");
            exit_code = 1;
        } else if (!wc_query_render_symbol_json(&db, wc_str_from_cstr(target_arg), &out)) {
            exit_code = 1;
        }
    } else if (strcmp(sub, "slice") == 0) {
        if (target_arg == nullptr) {
            fprintf(stderr, "wc query slice: missing symbol name\n");
            exit_code = 1;
        } else if (!wc_query_render_slice_json(&db, &sources, wc_str_from_cstr(target_arg), &out)) {
            exit_code = 1;
        }
    } else if (strcmp(sub, "inspect") == 0) {
        if (target_arg == nullptr) {
            fprintf(stderr, "wc query inspect: missing byte offset or line:col\n");
            exit_code = 1;
        } else {
            u32 offset = 0;
            const char *colon = strchr(target_arg, ':');
            if (colon != nullptr) {
                u32 line = (u32)strtoul(target_arg, nullptr, 10);
                u32 col = (u32)strtoul(colon + 1, nullptr, 10);
                if (line > 0 && line <= sf->line_count) {
                    offset = sf->line_starts[line - 1] + (col > 0 ? col - 1 : 0);
                }
            } else {
                offset = (u32)strtoul(target_arg, nullptr, 10);
            }
            (void)wc_query_render_inspect_json(&sema, smod, &sources, offset, &out);
        }
    } else {
        fprintf(stderr, "wc query: unknown subcommand '%s'\n", sub);
        exit_code = 1;
    }

    if (out.len > 0) {
        wc_buf_push_char(&out, '\n');
        fwrite(out.data, 1, out.len, stdout);
    }

    wc_buf_free(&out);
    wc_query_db_free(&db);
    wc_sema_free(&sema);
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
    if (strcmp(cmd, "serve") == 0) {
        return wc_serve_stdio();
    }
    if (strcmp(cmd, "query") == 0) {
        return cmd_query(argc, argv);
    }

    CliOpts opts;
    if (!parse_cli_opts(argc, argv, 2, &opts)) {
        return 1;
    }
    if (opts.input_path == nullptr) {
        fprintf(stderr, "wc %s: missing input file\n", cmd);
        return 1;
    }

    if (strcmp(cmd, "lex") == 0) return cmd_lex(opts.input_path, opts.json);
    if (strcmp(cmd, "parse") == 0) return cmd_parse(opts.input_path);
    if (strcmp(cmd, "check") == 0) return cmd_check(opts.input_path, opts.json);
    if (strcmp(cmd, "fmt") == 0) return cmd_fmt(opts.input_path, opts.write_in_place, opts.check_only);
    if (strcmp(cmd, "emit-ir") == 0) return cmd_compile(opts.input_path, MODE_EMIT_IR, nullptr, false, 0);
    if (strcmp(cmd, "emit-c") == 0) return cmd_compile(opts.input_path, MODE_EMIT_C, nullptr, opts.emit_lines, 0);
    if (strcmp(cmd, "build") == 0) return cmd_compile(opts.input_path, MODE_BUILD, opts.out_path, opts.emit_lines, opts.opt_level);
    if (strcmp(cmd, "run") == 0) return cmd_compile(opts.input_path, MODE_RUN, nullptr, opts.emit_lines, opts.opt_level);
    if (strcmp(cmd, "test") == 0) return cmd_compile(opts.input_path, MODE_TEST, nullptr, opts.emit_lines, opts.opt_level);

    fprintf(stderr, "wc: unknown command '%s'\n\n", cmd);
    print_usage();
    return 1;
}

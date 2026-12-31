#include "core/arena.h"
#include "core/blake3.h"
#include "core/common.h"
#include "core/intern.h"
#include "core/map.h"
#include "diag/diag.h"
#include "ast/ast.h"
#include "core/fs.h"
#include "fmt/fmt.h"
#include "gen/c23.h"
#include "ir/wir.h"
#include "lex/lexer.h"
#include "parse/parser.h"
#include "query/db.h"
#include "query/serve.h"
#include "sema/sema.h"

static int g_tests_run = 0;
static int g_tests_failed = 0;

#define TEST_CHECK(cond)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "  FAIL (%s:%d): %s\n", __FILE__, __LINE__, #cond);                    \
            g_tests_failed++;                                                                      \
            return;                                                                                \
        }                                                                                          \
    } while (0)

#define RUN_TEST(fn)                                                                               \
    do {                                                                                           \
        int _before = g_tests_failed;                                                              \
        g_tests_run++;                                                                             \
        fn();                                                                                      \
        if (g_tests_failed == _before) {                                                           \
            printf("  [PASS] %s\n", #fn);                                                          \
        }                                                                                          \
    } while (0)

// --- Phase 0 Unit Tests ---

static void test_arena_basic(void) {
    WcArena a;
    wc_arena_init(&a, 256);

    int *x = WC_ARENA_NEW(&a, int);
    TEST_CHECK(x != nullptr && *x == 0);
    *x = 42;

    // Force multiple chunks
    for (int i = 0; i < 100; i++) {
        u64 *v = WC_ARENA_NEW(&a, u64);
        TEST_CHECK(((uintptr_t)v % alignof(u64)) == 0);
        *v = (u64)i;
    }

    WcStr s = wc_arena_str_copy(&a, WC_STR_LIT("hello arena"));
    TEST_CHECK(wc_str_eq_cstr(s, "hello arena"));

    wc_arena_reset(&a);
    TEST_CHECK(a.total_allocated == 0);
    WcStr s2 = wc_arena_str_copy(&a, WC_STR_LIT("reused"));
    TEST_CHECK(wc_str_eq_cstr(s2, "reused"));

    wc_arena_free(&a);
}

static void test_interner_basic(void) {
    WcInterner intern;
    wc_interner_init(&intern);

    WcSymId a1 = wc_intern_cstr(&intern, "hello");
    WcSymId a2 = wc_intern_cstr(&intern, "hello");
    WcSymId b1 = wc_intern_cstr(&intern, "getText");
    WcSymId c1 = wc_intern_cstr(&intern, "get_text");

    TEST_CHECK(a1 != WC_SYM_NONE);
    TEST_CHECK(a1 == a2);
    TEST_CHECK(a1 != b1);
    TEST_CHECK(b1 != c1);
    TEST_CHECK(wc_str_eq_cstr(wc_intern_get(&intern, b1), "getText"));

    // Stress resize
    char buf[32];
    for (int i = 0; i < 500; i++) {
        snprintf(buf, sizeof(buf), "sym_%d", i);
        WcSymId id = wc_intern_cstr(&intern, buf);
        TEST_CHECK(id == wc_intern_cstr(&intern, buf));
        TEST_CHECK(wc_str_eq_cstr(wc_intern_get(&intern, id), buf));
    }

    wc_interner_free(&intern);
}

static void test_map_basic(void) {
    WcMap map;
    wc_map_init(&map);

    for (u64 i = 1; i <= 200; i++) {
        TEST_CHECK(wc_map_put(&map, i * 7, (void *)(uintptr_t)(i * 10)));
    }
    TEST_CHECK(map.len == 200);

    // Overwrite existing
    TEST_CHECK(!wc_map_put(&map, 7, (void *)(uintptr_t)999));
    void *val = nullptr;
    TEST_CHECK(wc_map_get(&map, 7, &val) && (uintptr_t)val == 999);

    // Delete & tombstone reuse
    for (u64 i = 2; i <= 100; i++) {
        TEST_CHECK(wc_map_remove(&map, i * 7));
        TEST_CHECK(!wc_map_has(&map, i * 7));
    }
    TEST_CHECK(map.len == 101);

    for (u64 i = 101; i <= 200; i++) {
        TEST_CHECK(wc_map_get(&map, i * 7, &val) && (uintptr_t)val == i * 10);
    }

    wc_map_free(&map);
}

static void test_blake3_vectors(void) {
    // Official BLAKE3 test vector: empty input ""
    WcHash256 h_empty = wc_blake3_hash("", 0);
    char hex[65];
    wc_hash256_to_hex(h_empty, hex);
    TEST_CHECK(strcmp(hex, "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262") ==
               0);

    // Official BLAKE3 test vector: "abc"
    WcHash256 h_abc = wc_blake3_hash("abc", 3);
    wc_hash256_to_hex(h_abc, hex);
    TEST_CHECK(strcmp(hex, "6437b3ac38465133ffb63b75273a8db548c558465d79db03fd359c6cd5bd9d85") ==
               0);

    // Official BLAKE3 test vector: 2048 bytes of [0, 1, 2, ..., 250, 0, 1, ...] (2 chunks!)
    u8 input[2048];
    for (usize i = 0; i < sizeof(input); i++) {
        input[i] = (u8)(i % 251);
    }
    WcHash256 h_2048 = wc_blake3_hash(input, sizeof(input));
    wc_hash256_to_hex(h_2048, hex);
    TEST_CHECK(strcmp(hex, "e776b6028c7cd22a4d0ba182a8bf62205d2ef576467e838ed6f2529b85fba24a") ==
               0);

    // Streaming equivalence check
    WcBlake3Hasher st;
    wc_blake3_init(&st);
    wc_blake3_update(&st, input, 333);
    wc_blake3_update(&st, input + 333, 1000);
    wc_blake3_update(&st, input + 1333, sizeof(input) - 1333);
    WcHash256 h_stream;
    wc_blake3_final(&st, h_stream.bytes);
    TEST_CHECK(wc_hash256_eq(h_2048, h_stream));
}

static void test_diagnostics_human_and_json(void) {
    WcSourceMgr mgr;
    wc_source_mgr_init(&mgr);
    u32 fid = wc_source_mgr_add(&mgr, WC_STR_LIT("src/example.w"),
                                WC_STR_LIT("fn main() {\n    var x = 1\n    x = 2\n}\n"));
    const WcSourceFile *f = wc_source_mgr_get(&mgr, fid);
    WcLoc loc = wc_source_file_loc(f, 30); // line 3, col 5 (`x = 2`)
    TEST_CHECK(loc.line == 3 && loc.col == 5);

    WcDiagEngine diags;
    wc_diag_init(&diags, &mgr);
    WcDiag *d = wc_diag_emit(&diags, WC_DIAG_ERROR, "W0302", (WcSpan){fid, 30, 31},
                             "cannot assign to immutable variable `x`");
    wc_diag_set_symbol(&diags, d, WC_STR_LIT("main::main"));
    wc_diag_add_fixit(&diags, d, "declare `x` as mutable", "high",
                      (WcDiagEdit){fid, 16, 19, WC_STR_LIT("var mut")});

    WcBuf human, json;
    wc_buf_init(&human);
    wc_buf_init(&json);
    wc_diag_render_human(&diags, &human);
    wc_diag_render_json(&diags, &json);

    TEST_CHECK(strstr(wc_buf_cstr(&human), "error[W0302]") != nullptr);
    TEST_CHECK(strstr(wc_buf_cstr(&human), "src/example.w:3:5") != nullptr);
    TEST_CHECK(strstr(wc_buf_cstr(&json), "\"code\":\"W0302\"") != nullptr);
    TEST_CHECK(strstr(wc_buf_cstr(&json), "\"symbol\":\"main::main\"") != nullptr);
    TEST_CHECK(strstr(wc_buf_cstr(&json), "\"replacement\":\"var mut\"") != nullptr);

    wc_buf_free(&human);
    wc_buf_free(&json);
    wc_diag_free(&diags);
    wc_source_mgr_free(&mgr);
}

// --- Phase 1 Frontend Tests ---

static void test_lexer_interpolation_and_ops(void) {
    WcSourceMgr mgr;
    wc_source_mgr_init(&mgr);
    const char *src =
        "/// Doc line\n"
        "/* outer /* nested */ comment */\n"
        "var x = 0..10\n"
        "var y = a +% b -% c *% d\n"
        "var s = \"hi {getName(\"nested {id}\")}!\"\n";
    u32 fid = wc_source_mgr_add(&mgr, WC_STR_LIT("lex.w"), wc_str_from_cstr(src));

    WcDiagEngine diags;
    wc_diag_init(&diags, &mgr);
    WcTokenList toks = wc_lexer_tokenize_all(wc_source_mgr_get(&mgr, fid), &diags);

    TEST_CHECK(diags.error_count == 0);
    TEST_CHECK(toks.len > 15);
    TEST_CHECK(toks.data[0].kind == WC_TOK_DOC_COMMENT);

    bool found_range = false;
    bool found_wrap_add = false;
    bool found_wrap_sub = false;
    bool found_wrap_mul = false;
    int interp_starts = 0;
    int interp_ends = 0;

    for (usize i = 0; i < toks.len; i++) {
        switch (toks.data[i].kind) {
        case WC_TOK_DOT2: found_range = true; break;
        case WC_TOK_PLUS_PCT: found_wrap_add = true; break;
        case WC_TOK_MINUS_PCT: found_wrap_sub = true; break;
        case WC_TOK_STAR_PCT: found_wrap_mul = true; break;
        case WC_TOK_STR_START: interp_starts++; break;
        case WC_TOK_STR_END: interp_ends++; break;
        default: break;
        }
    }

    TEST_CHECK(found_range);
    TEST_CHECK(found_wrap_add && found_wrap_sub && found_wrap_mul);
    TEST_CHECK(interp_starts == 2 && interp_ends == 2);

    wc_token_list_free(&toks);
    wc_diag_free(&diags);
    wc_source_mgr_free(&mgr);
}

static void verify_sample_file(const char *rel_path) {
    char full_path[512];
    snprintf(full_path, sizeof(full_path), "%s/%s", WC_SOURCE_DIR, rel_path);

    WcSourceMgr mgr;
    wc_source_mgr_init(&mgr);
    u32 fid = 0;
    bool loaded = wc_source_mgr_load(&mgr, full_path, &fid);
    if (!loaded) {
        fprintf(stderr, "  FAIL: could not load sample %s\n", full_path);
        g_tests_failed++;
        wc_source_mgr_free(&mgr);
        return;
    }

    WcArena arena1, arena2;
    wc_arena_init(&arena1, 64 * 1024);
    wc_arena_init(&arena2, 64 * 1024);
    WcDiagEngine diags;
    wc_diag_init(&diags, &mgr);

    const WcSourceFile *file = wc_source_mgr_get(&mgr, fid);
    WcModule *mod1 = wc_parse_file(&arena1, file, &diags);
    if (diags.error_count > 0) {
        WcBuf err_buf;
        wc_buf_init(&err_buf);
        wc_diag_render_human(&diags, &err_buf);
        fprintf(stderr, "  FAIL: parse errors in %s:\n%s\n", rel_path, wc_buf_cstr(&err_buf));
        wc_buf_free(&err_buf);
        g_tests_failed++;
        goto cleanup;
    }
    TEST_CHECK(mod1->item_count > 0);

    // Verify JSON AST output is non-empty and well-framed
    WcBuf json;
    wc_buf_init(&json);
    wc_ast_render_json(mod1, &mgr, &json);
    TEST_CHECK(json.len > 20 && json.data[0] == '{' && json.data[json.len - 1] == '}');
    wc_buf_free(&json);

    // Format pass 1
    WcBuf fmt1, fmt2;
    wc_buf_init(&fmt1);
    wc_buf_init(&fmt2);
    wc_fmt_module(mod1, &fmt1);

    // Re-parse formatted output and format pass 2 -> must be byte-for-byte identical!
    u32 fid2 = wc_source_mgr_add(&mgr, WC_STR_LIT("fmt_pass1.w"), wc_buf_as_str(&fmt1));
    WcModule *mod2 = wc_parse_file(&arena2, wc_source_mgr_get(&mgr, fid2), &diags);
    if (diags.error_count > 0) {
        WcBuf err_buf;
        wc_buf_init(&err_buf);
        wc_diag_render_human(&diags, &err_buf);
        fprintf(stderr, "  FAIL: re-parse errors after fmt on %s:\n%s\n--- Formatted ---\n%s\n",
                rel_path, wc_buf_cstr(&err_buf), wc_buf_cstr(&fmt1));
        wc_buf_free(&err_buf);
        g_tests_failed++;
        wc_buf_free(&fmt1);
        wc_buf_free(&fmt2);
        goto cleanup;
    }

    wc_fmt_module(mod2, &fmt2);
    if (!wc_str_eq(wc_buf_as_str(&fmt1), wc_buf_as_str(&fmt2))) {
        fprintf(stderr, "  FAIL: formatter not idempotent on %s\n", rel_path);
        g_tests_failed++;
    }

    // Phase 2 & 3: Full semantic analysis + WIR lowering + WIR verifier + C23 emission!
    {
        WcSemaCtx sema;
        wc_sema_init(&sema, &mgr, &diags);
        WcSemModule *sem_mod = wc_sema_check_module(&sema, mod1);
        if (diags.error_count > 0) {
            WcBuf err_buf;
            wc_buf_init(&err_buf);
            wc_diag_render_human(&diags, &err_buf);
            fprintf(stderr, "  FAIL: sema errors in %s:\n%s\n", rel_path, wc_buf_cstr(&err_buf));
            wc_buf_free(&err_buf);
            g_tests_failed++;
        } else {
            WcWirModule *wir = wc_wir_lower(&sema, sem_mod);
            if (!wc_wir_verify(wir, &diags)) {
                WcBuf err_buf;
                wc_buf_init(&err_buf);
                wc_diag_render_human(&diags, &err_buf);
                fprintf(stderr, "  FAIL: WIR verify errors in %s:\n%s\n", rel_path,
                        wc_buf_cstr(&err_buf));
                wc_buf_free(&err_buf);
                g_tests_failed++;
            } else {
                WcBuf c_out;
                wc_buf_init(&c_out);
                wc_c23_emit(wir, (WcC23Options){.emit_line_directives = true}, &c_out);
                TEST_CHECK(c_out.len > 40);
                wc_buf_free(&c_out);
            }
            wc_wir_module_free(wir);
        }
        wc_sema_free(&sema);
    }

    wc_buf_free(&fmt1);
    wc_buf_free(&fmt2);

cleanup:
    wc_diag_free(&diags);
    wc_arena_free(&arena1);
    wc_arena_free(&arena2);
    wc_source_mgr_free(&mgr);
}

static void test_all_sample_programs(void) {
    static const char *SAMPLES[] = {
        "tests/samples/01_hello.w",
        "tests/samples/02_greet_arena.w",
        "tests/samples/03_camel_and_snake.w",
        "tests/samples/04_geometry_impl.w",
        "tests/samples/05_error_handling.w",
        "tests/samples/06_json_lexer.w",
        "tests/samples/07_arena_allocator.w",
        "tests/samples/08_cli_args.w",
        "tests/samples/09_generics_vec.w",
        "tests/samples/10_string_interp.w",
        "tests/samples/11_inline_tests.w",
        "tests/samples/12_min_grep.w",
    };

    for (usize i = 0; i < WC_ARRAY_LEN(SAMPLES); i++) {
        verify_sample_file(SAMPLES[i]);
    }
}

static void test_error_recovery_invalid_files(void) {
    static const char *INVALIDS[] = {
        "tests/invalid/01_missing_expr.w",
        "tests/invalid/02_bad_struct_field.w",
    };

    for (usize i = 0; i < WC_ARRAY_LEN(INVALIDS); i++) {
        char full_path[512];
        snprintf(full_path, sizeof(full_path), "%s/%s", WC_SOURCE_DIR, INVALIDS[i]);

        WcSourceMgr mgr;
        wc_source_mgr_init(&mgr);
        u32 fid = 0;
        TEST_CHECK(wc_source_mgr_load(&mgr, full_path, &fid));

        WcArena arena;
        wc_arena_init(&arena, 32 * 1024);
        WcDiagEngine diags;
        wc_diag_init(&diags, &mgr);

        WcModule *mod = wc_parse_file(&arena, wc_source_mgr_get(&mgr, fid), &diags);
        // Must report diagnostics AND recover to parse subsequent valid functions!
        TEST_CHECK(diags.error_count >= 1);
        TEST_CHECK(mod->item_count >= 2);

        bool recovered_fn = false;
        for (usize j = 0; j < mod->item_count; j++) {
            if (mod->items[j]->kind == WC_ITEM_FN &&
                (wc_str_eq_cstr(mod->items[j]->fn_decl.name, "still_valid") ||
                 wc_str_eq_cstr(mod->items[j]->fn_decl.name, "after_error"))) {
                recovered_fn = true;
            }
        }
        TEST_CHECK(recovered_fn);

        wc_diag_free(&diags);
        wc_arena_free(&arena);
        wc_source_mgr_free(&mgr);
    }
}

// --- Phase 2 Semantic & Ownership Tests ---

static bool check_snippet_expect_code(const char *src, const char *expected_code,
                                      bool expect_fixit, const char *fixit_substr) {
    WcSourceMgr mgr;
    wc_source_mgr_init(&mgr);
    u32 fid = wc_source_mgr_add(&mgr, WC_STR_LIT("snippet.w"), wc_str_from_cstr(src));

    WcArena arena;
    wc_arena_init(&arena, 32 * 1024);
    WcDiagEngine diags;
    wc_diag_init(&diags, &mgr);

    WcModule *mod = wc_parse_file(&arena, wc_source_mgr_get(&mgr, fid), &diags);
    WcSemaCtx sema;
    wc_sema_init(&sema, &mgr, &diags);
    (void)wc_sema_check_module(&sema, mod);

    bool found_code = false;
    bool found_fixit = !expect_fixit;
    for (usize i = 0; i < diags.count; i++) {
        if (wc_str_eq_cstr(diags.items[i].code, expected_code)) {
            found_code = true;
            if (expect_fixit && diags.items[i].fixit_count > 0) {
                WcBuf j;
                wc_buf_init(&j);
                wc_diag_render_json(&diags, &j);
                if (fixit_substr == nullptr || strstr(wc_buf_cstr(&j), fixit_substr) != nullptr) {
                    found_fixit = true;
                }
                wc_buf_free(&j);
            }
        }
    }

    if (!found_code || !found_fixit) {
        WcBuf out;
        wc_buf_init(&out);
        wc_diag_render_human(&diags, &out);
        fprintf(stderr, "  FAIL: expected code %s (fixit=%d) on snippet, got:\n%s\n",
                expected_code, (int)expect_fixit, wc_buf_cstr(&out));
        wc_buf_free(&out);
    }

    wc_sema_free(&sema);
    wc_diag_free(&diags);
    wc_arena_free(&arena);
    wc_source_mgr_free(&mgr);
    return found_code && found_fixit;
}

static void test_sema_modules_and_visibility(void) {
    // 1. Valid cross-module `pub` call
    {
        char path[512];
        snprintf(path, sizeof(path), "%s/tests/modules/main_ok.w", WC_SOURCE_DIR);
        WcSourceMgr mgr;
        wc_source_mgr_init(&mgr);
        u32 fid = 0;
        TEST_CHECK(wc_source_mgr_load(&mgr, path, &fid));
        WcArena arena;
        wc_arena_init(&arena, 32 * 1024);
        WcDiagEngine diags;
        wc_diag_init(&diags, &mgr);
        WcModule *mod = wc_parse_file(&arena, wc_source_mgr_get(&mgr, fid), &diags);
        WcSemaCtx sema;
        wc_sema_init(&sema, &mgr, &diags);
        (void)wc_sema_check_module(&sema, mod);
        TEST_CHECK(diags.error_count == 0);
        wc_sema_free(&sema);
        wc_diag_free(&diags);
        wc_arena_free(&arena);
        wc_source_mgr_free(&mgr);
    }

    // 2. Private cross-module call -> W0210 + `pub ` fix-it!
    {
        char path[512];
        snprintf(path, sizeof(path), "%s/tests/modules/main_private_err.w", WC_SOURCE_DIR);
        WcSourceMgr mgr;
        wc_source_mgr_init(&mgr);
        u32 fid = 0;
        TEST_CHECK(wc_source_mgr_load(&mgr, path, &fid));
        WcArena arena;
        wc_arena_init(&arena, 32 * 1024);
        WcDiagEngine diags;
        wc_diag_init(&diags, &mgr);
        WcModule *mod = wc_parse_file(&arena, wc_source_mgr_get(&mgr, fid), &diags);
        WcSemaCtx sema;
        wc_sema_init(&sema, &mgr, &diags);
        (void)wc_sema_check_module(&sema, mod);
        TEST_CHECK(diags.error_count == 1);
        TEST_CHECK(wc_str_eq_cstr(diags.items[0].code, "W0210"));
        TEST_CHECK(diags.items[0].fixit_count == 1);
        wc_sema_free(&sema);
        wc_diag_free(&diags);
        wc_arena_free(&arena);
        wc_source_mgr_free(&mgr);
    }
}

static void test_sema_generics_and_mono(void) {
    const char *src =
        "pub struct Box[T] { val: T }\n"
        "pub fn swap[T](a: &mut T, b: &mut T) {\n"
        "    var tmp = *a\n"
        "    *a = *b\n"
        "    *b = tmp\n"
        "}\n"
        "fn main() {\n"
        "    var mut x: i64 = 1\n"
        "    var mut y: i64 = 2\n"
        "    swap(&mut x, &mut y)\n"
        "    var b = Box[i64] { val: x }\n"
        "    var _z = b.val\n"
        "}\n";
    WcSourceMgr mgr;
    wc_source_mgr_init(&mgr);
    u32 fid = wc_source_mgr_add(&mgr, WC_STR_LIT("gen.w"), wc_str_from_cstr(src));
    WcArena arena;
    wc_arena_init(&arena, 32 * 1024);
    WcDiagEngine diags;
    wc_diag_init(&diags, &mgr);
    WcModule *mod = wc_parse_file(&arena, wc_source_mgr_get(&mgr, fid), &diags);
    WcSemaCtx sema;
    wc_sema_init(&sema, &mgr, &diags);
    (void)wc_sema_check_module(&sema, mod);

    TEST_CHECK(diags.error_count == 0);
    // Both `swap[i64]` (inferred) and `Box[i64]` (explicit) recorded in monomorphization table!
    TEST_CHECK(sema.mono_count >= 2);

    wc_sema_free(&sema);
    wc_diag_free(&diags);
    wc_arena_free(&arena);
    wc_source_mgr_free(&mgr);
}

static void test_sema_ownership_and_safety_negatives(void) {
    // 1. Use of uninitialized variable -> W0301
    TEST_CHECK(check_snippet_expect_code(
        "fn f() -> i64 { var x: i64\n return x }\n",
        "W0301", false, nullptr));

    // 2. Assign to immutable variable -> W0302 + `var mut` fix-it
    TEST_CHECK(check_snippet_expect_code(
        "fn f() { var x = 1\n x = 2 }\n",
        "W0302", true, "\"replacement\":\"var mut\""));

    // 3. Mutable borrow of immutable variable -> W0302 + `var mut` fix-it
    TEST_CHECK(check_snippet_expect_code(
        "fn bump(p: &mut i64) { *p += 1 }\n"
        "fn f() { var x = 1\n bump(&mut x) }\n",
        "W0302", true, "\"replacement\":\"var mut\""));

    // 4. Use-after-move on owned non-copy type (`Arena`) -> W0304
    TEST_CHECK(check_snippet_expect_code(
        "import std::mem\n"
        "fn consume(a: mem::Arena) { var _x = a }\n"
        "fn f() {\n"
        "    var a = mem::Arena::new()\n"
        "    consume(a)\n"
        "    consume(a)\n"
        "}\n",
        "W0304", false, nullptr));

    // 5. Lexical borrow conflict (&x active while taking &mut x) -> W0305
    TEST_CHECK(check_snippet_expect_code(
        "fn f() {\n"
        "    var mut x = 10\n"
        "    var r = &x\n"
        "    var m = &mut x\n"
        "    var _a = *r + *m\n"
        "}\n",
        "W0305", false, nullptr));

    // 6. Same-call mutable alias conflict (`swap(&mut a, &mut a)`) -> W0305
    TEST_CHECK(check_snippet_expect_code(
        "fn swap[T](a: &mut T, b: &mut T) { var t = *a\n *a = *b\n *b = t }\n"
        "fn f() { var mut a = 1\n swap(&mut a, &mut a) }\n",
        "W0305", false, nullptr));

    // 7. Escaping reference to local stack variable -> W0306
    TEST_CHECK(check_snippet_expect_code(
        "fn badRef() -> &i64 { var x = 42\n return &x }\n",
        "W0306", false, nullptr));

    // 8. Non-exhaustive `match` on enum -> W0214
    TEST_CHECK(check_snippet_expect_code(
        "enum Color { Red, Green, Blue }\n"
        "fn f(c: Color) -> i64 {\n"
        "    return match c { Color::Red => 1, Color::Green => 2 }\n"
        "}\n",
        "W0214", false, nullptr));

    // 9. Unhandled error union statement -> W0308 + `?` fix-it
    TEST_CHECK(check_snippet_expect_code(
        "import std::io\n"
        "fn f() -> ! { io::write(\"hi\")\n return ok }\n",
        "W0308", true, "\"replacement\":\"?\""));

    // 10. `?` and `errdefer` in non-fallible function -> W0307, W0309
    TEST_CHECK(check_snippet_expect_code(
        "import std::io\n"
        "fn f() { io::write(\"hi\")? }\n",
        "W0307", false, nullptr));
    TEST_CHECK(check_snippet_expect_code(
        "import std::io\n"
        "fn f() { errdefer io::print(\"oops\") }\n",
        "W0309", false, nullptr));

    // 11. Raw pointer deref & extern call outside `unsafe` -> W0310
    TEST_CHECK(check_snippet_expect_code(
        "fn f(p: *u8) -> u8 { return *p }\n",
        "W0310", false, nullptr));
    TEST_CHECK(check_snippet_expect_code(
        "extern \"C\" fn malloc(n: usize) -> *mut u8\n"
        "fn f() { var _p = malloc(16) }\n",
        "W0310", false, nullptr));

    // 12. Non-boolean `if` condition -> W0205
    TEST_CHECK(check_snippet_expect_code(
        "fn f(x: i64) { if x { return } }\n",
        "W0205", false, nullptr));

    // 13. Unused variable warning -> W0401 + `_` fix-it
    TEST_CHECK(check_snippet_expect_code(
        "fn f() { var unused = 42 }\n",
        "W0401", true, "\"replacement\":\"_\""));

    // 14. Missing return path in non-void function -> W0216
    TEST_CHECK(check_snippet_expect_code(
        "fn maybeRet(c: bool) -> i64 { if c { return 1 } }\n",
        "W0216", false, nullptr));

    // 15. Trait impl missing required method -> W0217
    TEST_CHECK(check_snippet_expect_code(
        "trait Drawable { fn draw(&self) }\n"
        "struct Circle { r: f64 }\n"
        "impl Drawable for Circle {}\n",
        "W0217", false, nullptr));

    // 16. Cross-module private struct field access -> W0210
    {
        char path[512];
        snprintf(path, sizeof(path), "%s/tests/modules/field_priv_tmp.w", WC_SOURCE_DIR);
        const char *bad_field =
            "import helper\n"
            "fn main() -> i64 {\n"
            "    var b = helper::makeBox(10)\n"
            "    return b.hidden\n"
            "}\n";
        WcSourceMgr mgr;
        wc_source_mgr_init(&mgr);
        u32 fid = wc_source_mgr_add(&mgr, wc_str_from_cstr(path), wc_str_from_cstr(bad_field));
        WcArena arena;
        wc_arena_init(&arena, 32 * 1024);
        WcDiagEngine diags;
        wc_diag_init(&diags, &mgr);
        WcModule *mod = wc_parse_file(&arena, wc_source_mgr_get(&mgr, fid), &diags);
        WcSemaCtx sema;
        wc_sema_init(&sema, &mgr, &diags);
        (void)wc_sema_check_module(&sema, mod);
        TEST_CHECK(diags.error_count == 1 && wc_str_eq_cstr(diags.items[0].code, "W0210"));
        wc_sema_free(&sema);
        wc_diag_free(&diags);
        wc_arena_free(&arena);
        wc_source_mgr_free(&mgr);
    }

    // 17. Duplicate top-level declaration & duplicate struct field -> W0218
    TEST_CHECK(check_snippet_expect_code(
        "fn dup() {}\nfn dup() {}\n",
        "W0218", false, nullptr));
    TEST_CHECK(check_snippet_expect_code(
        "struct Bad { a: i64, a: f64 }\n",
        "W0218", false, nullptr));

    // 18. `break` escaping `defer` inside a loop -> W0212
    TEST_CHECK(check_snippet_expect_code(
        "fn f() { loop { defer { break } } }\n",
        "W0212", false, nullptr));

    // 19. Non-exhaustive `match` on `?i64` option -> W0214
    TEST_CHECK(check_snippet_expect_code(
        "fn f(o: ?i64) -> i64 { return match o { none => 0 } }\n",
        "W0214", false, nullptr));
}

// --- Phase 3 End-to-End Native Compilation & Execution Tests ---

static bool compile_and_run_w(const char *w_source, const char *tag, int expected_rc,
                              const char *expected_stdout_substr) {
    WcSourceMgr mgr;
    wc_source_mgr_init(&mgr);
    u32 fid = wc_source_mgr_add(&mgr, wc_str_from_cstr(tag), wc_str_from_cstr(w_source));

    WcArena arena;
    wc_arena_init(&arena, 64 * 1024);
    WcDiagEngine diags;
    wc_diag_init(&diags, &mgr);

    WcModule *ast = wc_parse_file(&arena, wc_source_mgr_get(&mgr, fid), &diags);
    if (diags.error_count > 0) {
        WcBuf e;
        wc_buf_init(&e);
        wc_diag_render_human(&diags, &e);
        fprintf(stderr, "  FAIL(%s): parse error:\n%s\n", tag, wc_buf_cstr(&e));
        wc_buf_free(&e);
        wc_diag_free(&diags);
        wc_arena_free(&arena);
        wc_source_mgr_free(&mgr);
        return false;
    }

    WcSemaCtx sema;
    wc_sema_init(&sema, &mgr, &diags);
    WcSemModule *sem_mod = wc_sema_check_module(&sema, ast);
    if (diags.error_count > 0) {
        WcBuf e;
        wc_buf_init(&e);
        wc_diag_render_human(&diags, &e);
        fprintf(stderr, "  FAIL(%s): sema error:\n%s\n", tag, wc_buf_cstr(&e));
        wc_buf_free(&e);
        wc_sema_free(&sema);
        wc_diag_free(&diags);
        wc_arena_free(&arena);
        wc_source_mgr_free(&mgr);
        return false;
    }

    WcWirModule *wir = wc_wir_lower(&sema, sem_mod);
    bool verified = wc_wir_verify(wir, &diags);
    if (!verified) {
        WcBuf e;
        wc_buf_init(&e);
        wc_diag_render_human(&diags, &e);
        fprintf(stderr, "  FAIL(%s): WIR verify failed:\n%s\n", tag, wc_buf_cstr(&e));
        wc_buf_free(&e);
        wc_wir_module_free(wir);
        wc_sema_free(&sema);
        wc_diag_free(&diags);
        wc_arena_free(&arena);
        wc_source_mgr_free(&mgr);
        return false;
    }

    WcBuf c_src;
    wc_buf_init(&c_src);
    wc_c23_emit(wir, (WcC23Options){.emit_line_directives = false}, &c_src);

    char c_path[512], exe_path[512], out_path[512], cmd[1600];
    snprintf(c_path, sizeof(c_path), "%s/build/wc_e2e_%s.c", WC_SOURCE_DIR, tag);
    snprintf(exe_path, sizeof(exe_path), "%s/build/wc_e2e_%s.exe", WC_SOURCE_DIR, tag);
    snprintf(out_path, sizeof(out_path), "%s/build/wc_e2e_%s.out", WC_SOURCE_DIR, tag);

    bool ok = wc_write_file(c_path, c_src.data, c_src.len);
    if (ok) {
        ok = wc_c23_compile_exe(c_path, exe_path, WC_STD_DIR, 1);
    }
    if (!ok) {
        fprintf(stderr, "  FAIL(%s): C23 compilation failed. Generated C:\n%s\n", tag,
                wc_buf_cstr(&c_src));
    } else {
#ifdef _WIN32
        snprintf(cmd, sizeof(cmd), "\"\"%s\" > \"%s\"\"", exe_path, out_path);
#else
        snprintf(cmd, sizeof(cmd), "\"%s\" > \"%s\"", exe_path, out_path);
#endif
        int rc = system(cmd);
        if (rc != expected_rc) {
            fprintf(stderr, "  FAIL(%s): expected exit code %d, got %d\n", tag, expected_rc, rc);
            ok = false;
        } else if (expected_stdout_substr != nullptr) {
            char *captured = nullptr;
            usize clen = 0;
            if (!wc_read_file(out_path, &captured, &clen)) {
                fprintf(stderr, "  FAIL(%s): could not read stdout file\n", tag);
                ok = false;
            } else {
                // Normalize CRLF -> LF for cross-platform output comparison
                usize w = 0;
                for (usize r = 0; r < clen; r++) {
                    if (captured[r] != '\r') captured[w++] = captured[r];
                }
                captured[w] = '\0';
                if (strstr(captured, expected_stdout_substr) == nullptr) {
                    fprintf(stderr, "  FAIL(%s): stdout missing '%s'; got:\n%s\n", tag,
                            expected_stdout_substr, captured);
                    ok = false;
                }
            }
            free(captured);
        }
    }

    remove(c_path);
    remove(exe_path);
    remove(out_path);
    wc_buf_free(&c_src);
    wc_wir_module_free(wir);
    wc_sema_free(&sema);
    wc_diag_free(&diags);
    wc_arena_free(&arena);
    wc_source_mgr_free(&mgr);
    return ok;
}

static void test_e2e_native_execution(void) {
    // 1. Hello World (`fn main() -> !`, `io::print`, `return ok`)
    TEST_CHECK(compile_and_run_w(
        "import std::io\n"
        "fn main() -> ! {\n"
        "    io::print(\"Hello, World.\")\n"
        "    return ok\n"
        "}\n",
        "hello", 0, "Hello, World."));

    // 2. Structs, Rust-style `impl`, `&mut self` (with `restrict`), string interpolation & loops
    TEST_CHECK(compile_and_run_w(
        "import std::io\n"
        "struct Counter { val: i64 }\n"
        "impl Counter {\n"
        "    fn new(start: i64) -> Counter { return Counter { val: start } }\n"
        "    fn add(&mut self, n: i64) { self.val += n }\n"
        "    fn get(&self) -> i64 { return self.val }\n"
        "}\n"
        "fn main() -> ! {\n"
        "    var mut c = Counter::new(10)\n"
        "    for i in 1..=5 { c.add(i) }\n"
        "    var total = c.get()\n"
        "    io::print(\"total={total}\")\n"
        "    return ok\n"
        "}\n",
        "counter_impl", 0, "total=25"));

    // 3. LIFO `defer`, `errdefer` (runs ONLY on error), `?` propagation, and `catch |e|`
    TEST_CHECK(compile_and_run_w(
        "import std::io\n"
        "enum MyErr { Boom }\n"
        "fn failing() -> i64!MyErr {\n"
        "    defer io::print(\"D1\")\n"
        "    errdefer io::print(\"E1\")\n"
        "    return err(MyErr::Boom)\n"
        "}\n"
        "fn succeeding() -> i64!MyErr {\n"
        "    defer io::print(\"D2\")\n"
        "    errdefer io::print(\"SHOULD_NOT_RUN\")\n"
        "    return 77\n"
        "}\n"
        "fn main() -> ! {\n"
        "    var a = failing() catch |_e| 10\n"
        "    var b = succeeding() catch |_e| 0\n"
        "    io::print(\"sum={a + b}\")\n"
        "    return ok\n"
        "}\n",
        "defer_err", 0, "E1\nD1\nD2\nsum=87"));

    // 4. Tagged `enum` + `match` payload extraction + wrapping arithmetic (`+%`) + Arena
    TEST_CHECK(compile_and_run_w(
        "import std::io\n"
        "import std::mem\n"
        "enum Expr { Num(i64), Add(i64, i64) }\n"
        "fn eval(e: Expr) -> i64 {\n"
        "    return match e {\n"
        "        Expr::Num(n) => n,\n"
        "        Expr::Add(a, b) => a + b,\n"
        "    }\n"
        "}\n"
        "fn main() -> ! {\n"
        "    var mut arena = mem::Arena::new()\n"
        "    defer arena.free()\n"
        "    var r = eval(Expr::Add(20, 22))\n"
        "    var wrap: u8 = 250\n"
        "    var w = wrap +% 10\n"
        "    io::print(\"eval={r} wrap={w}\")\n"
        "    return ok\n"
        "}\n",
        "enum_match_wrap", 0, "eval=42 wrap=4"));

    // 5. Monomorphized generics (`swap[i64]`, `swap[f64]`, `Box[i64]`, `Box[f64]`) + ring-buf fmt loop!
    TEST_CHECK(compile_and_run_w(
        "import std::io\n"
        "struct Box[T] { val: T }\n"
        "fn swap[T](a: &mut T, b: &mut T) {\n"
        "    var tmp = *a\n"
        "    *a = *b\n"
        "    *b = tmp\n"
        "}\n"
        "fn main() -> ! {\n"
        "    var mut x: i64 = 10\n"
        "    var mut y: i64 = 20\n"
        "    swap(&mut x, &mut y)\n"
        "    var mut p: f64 = 1.5\n"
        "    var mut q: f64 = 2.5\n"
        "    swap(&mut p, &mut q)\n"
        "    var bi = Box[i64] { val: x }\n"
        "    var bf = Box[f64] { val: p }\n"
        "    var mut last = \"\"\n"
        "    for i in 0..2000 {\n"
        "        last = \"i={i} bi={bi.val} bf={bf.val}\"\n"
        "    }\n"
        "    io::print(last)\n"
        "    return ok\n"
        "}\n",
        "mono_generics_fmt", 0, "i=1999 bi=20 bf=2.5"));

    // 6. Option `?T` match unwrapping + WIR constant folding & dead-branch pruning
    TEST_CHECK(compile_and_run_w(
        "import std::io\n"
        "fn unwrapOr(opt: ?i64, fallback: i64) -> i64 {\n"
        "    return match opt {\n"
        "        none => fallback,\n"
        "        v => v + (2 * 5),\n"
        "    }\n"
        "}\n"
        "fn main() -> ! {\n"
        "    var a: ?i64 = 32\n"
        "    var b: ?i64 = none\n"
        "    var r1 = unwrapOr(a, 0)\n"
        "    var r2 = unwrapOr(b, 7)\n"
        "    io::print(\"r1={r1} r2={r2}\")\n"
        "    return ok\n"
        "}\n",
        "option_match_opt", 0, "r1=42 r2=7"));
}

// --- Phase 4 Incremental Semantic DB, Impact & AI Query Tests ---

static void test_query_db_and_cache_roundtrip(void) {
    char path[512], cache_path[512];
    snprintf(path, sizeof(path), "%s/tests/modules/main_ok.w", WC_SOURCE_DIR);
    snprintf(cache_path, sizeof(cache_path), "%s/build/test_wc_cache_index.json", WC_SOURCE_DIR);

    WcSourceMgr mgr;
    wc_source_mgr_init(&mgr);
    u32 fid = 0;
    TEST_CHECK(wc_source_mgr_load(&mgr, path, &fid));

    WcArena arena;
    wc_arena_init(&arena, 64 * 1024);
    WcDiagEngine diags;
    wc_diag_init(&diags, &mgr);
    WcModule *ast = wc_parse_file(&arena, wc_source_mgr_get(&mgr, fid), &diags);
    WcSemaCtx sema;
    wc_sema_init(&sema, &mgr, &diags);
    (void)wc_sema_check_module(&sema, ast);
    TEST_CHECK(diags.error_count == 0);

    WcQueryDb db;
    wc_query_db_init(&db);
    wc_query_db_build(&db, &sema);

    const WcItemRecord *dbl = wc_query_db_find(&db, WC_STR_LIT("helper::doubleVal"));
    const WcItemRecord *mn = wc_query_db_find(&db, WC_STR_LIT("main_ok::main"));
    TEST_CHECK(dbl != nullptr && mn != nullptr);
    TEST_CHECK(strlen(dbl->sig_hash) == 64 && strlen(dbl->body_hash) == 64);
    // Forward dep: main_ok::main -> helper::doubleVal; Reverse dep: helper::doubleVal <- main_ok::main
    TEST_CHECK(mn->dep_count >= 1);
    TEST_CHECK(dbl->rdep_count >= 1);

    // Save to cache & reload into fresh DB
    TEST_CHECK(wc_query_db_save_cache(&db, cache_path));
    WcQueryDb reloaded;
    wc_query_db_init(&reloaded);
    TEST_CHECK(wc_query_db_load_cache(&reloaded, cache_path));
    TEST_CHECK(reloaded.item_count == db.item_count);

    const WcItemRecord *dbl2 = wc_query_db_find(&reloaded, WC_STR_LIT("helper::doubleVal"));
    TEST_CHECK(dbl2 != nullptr);
    TEST_CHECK(strcmp(dbl->sig_hash, dbl2->sig_hash) == 0);
    TEST_CHECK(strcmp(dbl->body_hash, dbl2->body_hash) == 0);
    TEST_CHECK(dbl2->rdep_count == dbl->rdep_count);

    remove(cache_path);
    wc_query_db_free(&reloaded);
    wc_query_db_free(&db);
    wc_sema_free(&sema);
    wc_diag_free(&diags);
    wc_arena_free(&arena);
    wc_source_mgr_free(&mgr);
}

static void test_query_impact_body_vs_interface(void) {
    const char *base_src =
        "fn leaf(x: i64) -> i64 { return x + 1 }\n"
        "fn mid(x: i64) -> i64 { return leaf(x) * 2 }\n"
        "fn top(x: i64) -> i64 { return mid(x) + 10 }\n"
        "fn unrelated() -> i64 { return 99 }\n";

    // Build baseline DB
    WcSourceMgr mgr;
    wc_source_mgr_init(&mgr);
    u32 fid = wc_source_mgr_add(&mgr, WC_STR_LIT("proj.w"), wc_str_from_cstr(base_src));
    WcArena arena;
    wc_arena_init(&arena, 64 * 1024);
    WcDiagEngine diags;
    wc_diag_init(&diags, &mgr);
    WcModule *ast = wc_parse_file(&arena, wc_source_mgr_get(&mgr, fid), &diags);
    WcSemaCtx sema;
    wc_sema_init(&sema, &mgr, &diags);
    (void)wc_sema_check_module(&sema, ast);
    WcQueryDb base_db;
    wc_query_db_init(&base_db);
    wc_query_db_build(&base_db, &sema);

    // Case 1: 1-line BODY-ONLY edit inside `leaf` -> SigHash unchanged, blast_radius EMPTY!
    const char *body_edit =
        "fn leaf(x: i64) -> i64 { return x + 42 }\n"
        "fn mid(x: i64) -> i64 { return leaf(x) * 2 }\n"
        "fn top(x: i64) -> i64 { return mid(x) + 10 }\n"
        "fn unrelated() -> i64 { return 99 }\n";
    WcBuf rep1;
    wc_buf_init(&rep1);
    bool ok1 = wc_query_speculative_impact(&base_db, "proj.w", wc_str_from_cstr(body_edit), &rep1);
    TEST_CHECK(ok1);
    TEST_CHECK(strstr(wc_buf_cstr(&rep1), "\"change\":\"body_only\"") != nullptr);
    TEST_CHECK(strstr(wc_buf_cstr(&rep1), "\"blast_radius\":[]") != nullptr);
    wc_buf_free(&rep1);

    // Case 2: 1-line INTERFACE edit changing `leaf(x: i64)` -> `leaf(x: i64, y: i64)`!
    // Must detect interface_changed, transitive blast_radius [mid, top] (NOT unrelated), AND error W0207!
    const char *sig_edit =
        "fn leaf(x: i64, y: i64) -> i64 { return x + y }\n"
        "fn mid(x: i64) -> i64 { return leaf(x) * 2 }\n"
        "fn top(x: i64) -> i64 { return mid(x) + 10 }\n"
        "fn unrelated() -> i64 { return 99 }\n";
    WcBuf rep2;
    wc_buf_init(&rep2);
    bool ok2 = wc_query_speculative_impact(&base_db, "proj.w", wc_str_from_cstr(sig_edit), &rep2);
    TEST_CHECK(!ok2);
    TEST_CHECK(strstr(wc_buf_cstr(&rep2), "\"change\":\"interface_changed\"") != nullptr);
    TEST_CHECK(strstr(wc_buf_cstr(&rep2), "\"proj::mid\"") != nullptr);
    TEST_CHECK(strstr(wc_buf_cstr(&rep2), "\"proj::top\"") != nullptr);
    TEST_CHECK(strstr(wc_buf_cstr(&rep2), "\"proj::unrelated\"") == nullptr);
    TEST_CHECK(strstr(wc_buf_cstr(&rep2), "\"code\":\"W0207\"") != nullptr);
    wc_buf_free(&rep2);

    wc_query_db_free(&base_db);
    wc_sema_free(&sema);
    wc_diag_free(&diags);
    wc_arena_free(&arena);
    wc_source_mgr_free(&mgr);
}

static void test_query_symbol_slice_inspect_and_serve(void) {
    const char *src =
        "import std::io\n"
        "import std::mem\n"
        "/// Adds two numbers.\n"
        "fn addPair(a: i64, b: i64) -> i64 { return a + b }\n"
        "fn main() -> ! {\n"
        "    var mut arena = mem::Arena::new()\n"
        "    defer arena.free()\n"
        "    var sum = addPair(10, 32)\n"
        "    io::print(\"sum={sum}\")\n"
        "    return ok\n"
        "}\n";

    WcSourceMgr mgr;
    wc_source_mgr_init(&mgr);
    u32 fid = wc_source_mgr_add(&mgr, WC_STR_LIT("app.w"), wc_str_from_cstr(src));
    WcArena arena;
    wc_arena_init(&arena, 64 * 1024);
    WcDiagEngine diags;
    wc_diag_init(&diags, &mgr);
    WcModule *ast = wc_parse_file(&arena, wc_source_mgr_get(&mgr, fid), &diags);
    WcSemaCtx sema;
    wc_sema_init(&sema, &mgr, &diags);
    WcSemModule *smod = wc_sema_check_module(&sema, ast);
    WcQueryDb db;
    wc_query_db_init(&db);
    wc_query_db_build(&db, &sema);

    // Symbol query
    WcBuf sym_j;
    wc_buf_init(&sym_j);
    TEST_CHECK(wc_query_render_symbol_json(&db, WC_STR_LIT("addPair"), &sym_j));
    TEST_CHECK(strstr(wc_buf_cstr(&sym_j), "\"doc\":\"Adds two numbers.\"") != nullptr);
    TEST_CHECK(strstr(wc_buf_cstr(&sym_j), "\"app::main\"") != nullptr);
    wc_buf_free(&sym_j);

    // Minimal semantic slice query
    WcBuf sl_j;
    wc_buf_init(&sl_j);
    TEST_CHECK(wc_query_render_slice_json(&db, &mgr, WC_STR_LIT("main"), &sl_j));
    TEST_CHECK(strstr(wc_buf_cstr(&sl_j), "\"dependencies\":[{\"id\":\"app::addPair\"") != nullptr);
    wc_buf_free(&sl_j);

    // Offset inspect query (inside `addPair(10, 32)` after `defer arena.free()`)
    const char *call_pos = strstr(src, "addPair(10, 32)");
    TEST_CHECK(call_pos != nullptr);
    u32 off = (u32)(call_pos - src) + 8; // inside `10`
    WcBuf ins_j;
    wc_buf_init(&ins_j);
    TEST_CHECK(wc_query_render_inspect_json(&sema, smod, &mgr, off, &ins_j));
    TEST_CHECK(strstr(wc_buf_cstr(&ins_j), "\"enclosing_symbol\":\"main\"") != nullptr);
    TEST_CHECK(strstr(wc_buf_cstr(&ins_j), "\"type\":\"i64\"") != nullptr);
    TEST_CHECK(strstr(wc_buf_cstr(&ins_j), "defer arena.free()") != nullptr);
    wc_buf_free(&ins_j);

    // Persistent JSON-RPC 2.0 `wc serve` protocol test
    WcServeState *srv = wc_serve_state_new();
    WcBuf resp;
    wc_buf_init(&resp);

    TEST_CHECK(wc_serve_handle_request(
        srv, WC_STR_LIT("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}"),
        &resp));
    TEST_CHECK(strstr(wc_buf_cstr(&resp), "\"wc/queryImpact\"") != nullptr);

    // Open in-memory document via LSP didOpen
    TEST_CHECK(wc_serve_handle_request(
        srv,
        WC_STR_LIT("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{"
                   "\"textDocument\":{\"uri\":\"mem_test.w\",\"text\":"
                   "\"fn foo(x: i64) -> i64 { return x + 1 }\\n"
                   "fn bar() -> i64 { return foo(5) }\\n\"}}}"),
        &resp));

    // Speculative in-memory impact check via `wc/queryImpact`
    TEST_CHECK(wc_serve_handle_request(
        srv,
        WC_STR_LIT("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"wc/queryImpact\",\"params\":{"
                   "\"file\":\"mem_test.w\",\"proposed_content\":"
                   "\"fn foo(x: i64, y: i64) -> i64 { return x + y }\\n"
                   "fn bar() -> i64 { return foo(5) }\\n\"}}"),
        &resp));
    TEST_CHECK(strstr(wc_buf_cstr(&resp), "\"interface_changed\"") != nullptr);
    TEST_CHECK(strstr(wc_buf_cstr(&resp), "\"mem_test::bar\"") != nullptr);
    TEST_CHECK(strstr(wc_buf_cstr(&resp), "\"W0207\"") != nullptr);

    // Standard LSP textDocument/definition & markdown hover (col 25 = `foo` in `return foo(5)`)
    TEST_CHECK(wc_serve_handle_request(
        srv,
        WC_STR_LIT("{\"jsonrpc\":\"2.0\",\"id\":4,\"method\":\"textDocument/definition\",\"params\":{"
                   "\"textDocument\":{\"uri\":\"mem_test.w\"},\"position\":{\"line\":1,\"character\":25}}}"),
        &resp));
    TEST_CHECK(strstr(wc_buf_cstr(&resp), "\"uri\":\"file:///mem_test.w\"") != nullptr);

    TEST_CHECK(wc_serve_handle_request(
        srv,
        WC_STR_LIT("{\"jsonrpc\":\"2.0\",\"id\":5,\"method\":\"textDocument/hover\",\"params\":{"
                   "\"textDocument\":{\"uri\":\"mem_test.w\"},\"position\":{\"line\":1,\"character\":25}}}"),
        &resp));
    TEST_CHECK(strstr(wc_buf_cstr(&resp), "\"kind\":\"markdown\"") != nullptr);

    // Clean shutdown + exit
    TEST_CHECK(wc_serve_handle_request(
        srv, WC_STR_LIT("{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"shutdown\"}"), &resp));
    TEST_CHECK(!wc_serve_handle_request(
        srv, WC_STR_LIT("{\"jsonrpc\":\"2.0\",\"method\":\"exit\"}"), &resp));

    wc_buf_free(&resp);
    wc_serve_state_free(srv);
    wc_query_db_free(&db);
    wc_sema_free(&sema);
    wc_diag_free(&diags);
    wc_arena_free(&arena);
    wc_source_mgr_free(&mgr);
}

int main(void) {
    printf("Running wc Phase 0, Phase 1, Phase 2, Phase 3 & Phase 4 tests...\n");
    RUN_TEST(test_arena_basic);
    RUN_TEST(test_interner_basic);
    RUN_TEST(test_map_basic);
    RUN_TEST(test_blake3_vectors);
    RUN_TEST(test_diagnostics_human_and_json);
    RUN_TEST(test_lexer_interpolation_and_ops);
    RUN_TEST(test_all_sample_programs);
    RUN_TEST(test_error_recovery_invalid_files);
    RUN_TEST(test_sema_modules_and_visibility);
    RUN_TEST(test_sema_generics_and_mono);
    RUN_TEST(test_sema_ownership_and_safety_negatives);
    RUN_TEST(test_e2e_native_execution);
    RUN_TEST(test_query_db_and_cache_roundtrip);
    RUN_TEST(test_query_impact_body_vs_interface);
    RUN_TEST(test_query_symbol_slice_inspect_and_serve);

    if (g_tests_failed > 0) {
        fprintf(stderr, "\nFAILED: %d failure(s) across %d test(s).\n", g_tests_failed, g_tests_run);
        return 1;
    }
    printf("\nALL %d TEST SUITES PASSED!\n", g_tests_run);
    return 0;
}

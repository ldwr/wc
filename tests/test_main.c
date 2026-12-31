#include "core/arena.h"
#include "core/blake3.h"
#include "core/common.h"
#include "core/intern.h"
#include "core/map.h"
#include "diag/diag.h"
#include "ast/ast.h"
#include "fmt/fmt.h"
#include "lex/lexer.h"
#include "parse/parser.h"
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

    // Phase 2: Full semantic analysis must pass with 0 errors on every sample!
    {
        WcSemaCtx sema;
        wc_sema_init(&sema, &mgr, &diags);
        (void)wc_sema_check_module(&sema, mod1);
        if (diags.error_count > 0) {
            WcBuf err_buf;
            wc_buf_init(&err_buf);
            wc_diag_render_human(&diags, &err_buf);
            fprintf(stderr, "  FAIL: sema errors in %s:\n%s\n", rel_path, wc_buf_cstr(&err_buf));
            wc_buf_free(&err_buf);
            g_tests_failed++;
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
}

int main(void) {
    printf("Running wc Phase 0, Phase 1 & Phase 2 tests...\n");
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

    if (g_tests_failed > 0) {
        fprintf(stderr, "\nFAILED: %d failure(s) across %d test(s).\n", g_tests_failed, g_tests_run);
        return 1;
    }
    printf("\nALL %d TEST SUITES PASSED!\n", g_tests_run);
    return 0;
}

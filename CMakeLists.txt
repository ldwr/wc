cmake_minimum_required(VERSION 4.0)

project(wc VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE "RelWithDebInfo" CACHE STRING "Build type" FORCE)
endif()

option(WC_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer when supported" OFF)

add_library(wc_lib STATIC
    src/core/arena.c
    src/core/intern.c
    src/core/map.c
    src/core/blake3.c
    src/core/fs.c
    src/diag/diag.c
    src/lex/lexer.c
    src/ast/ast_json.c
    src/parse/parser.c
    src/fmt/fmt.c
    src/sema/types.c
    src/sema/builtins.c
    src/sema/sema.c
    src/sema/check_body.c
    src/ir/wir_lower.c
    src/ir/wir_verify.c
    src/gen/c23.c
    src/query/db.c
    src/query/queries.c
    src/query/serve.c
)

target_include_directories(wc_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)

if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(wc_lib PUBLIC
        -Wall
        -Wextra
        -Wpedantic
        -Werror
        -Wshadow
        -Wstrict-prototypes
        -Wmissing-prototypes
    )
    if(WC_ENABLE_SANITIZERS)
        target_compile_options(wc_lib PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(wc_lib PUBLIC -fsanitize=address,undefined)
    endif()
endif()

add_executable(wc src/main.c)
target_link_libraries(wc PRIVATE wc_lib)
target_compile_definitions(wc PRIVATE WC_STD_DIR="${CMAKE_CURRENT_SOURCE_DIR}/std")

enable_testing()

add_executable(wc_tests tests/test_main.c)
target_link_libraries(wc_tests PRIVATE wc_lib)
target_compile_definitions(wc_tests PRIVATE
    WC_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    WC_STD_DIR="${CMAKE_CURRENT_SOURCE_DIR}/std"
)

add_test(NAME wc_unit_and_frontend_tests COMMAND wc_tests)

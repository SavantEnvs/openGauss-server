// Fuzzes libog_query's raw SQL parser (src/bin/libog_query): lexer, grammar and the parse-tree -> JSON walker,
// with the parser's Asserts enabled.
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

extern "C" {
void og_query_release_state(void);
bool og_query_parse_checked(const char* str);  // mayhem/og_state.cpp
}

// The snapshot compiles with USE_ASSERT_CHECKING, but Trap() only fires when assert_enabled is set, and
// src_mock.cpp defaults it to false. A cassert server defaults it to true (guc.cpp), so turn it on here.
// Declared outside extern "C": src_mock.cpp is C++, so the THR_LOCAL variable has C++ linkage.
extern __thread bool assert_enabled;

extern "C" int LLVMFuzzerInitialize(int* argc, char*** argv)
{
    (void)argc;
    (void)argv;
    assert_enabled = true;
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    char* sql = (char*)malloc(size + 1);
    if (sql == NULL) {
        return -1;
    }
    memcpy(sql, data, size);
    sql[size] = '\0';

    // Same lexer -> grammar -> JSON walker path as raw_parser_opengauss_dolphin(); see og_state.cpp for why
    // the harness uses its own copy of that driver.
    (void)og_query_parse_checked(sql);
    og_query_release_state();
    free(sql);
    return 0;
}

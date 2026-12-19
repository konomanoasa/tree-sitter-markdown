#include "../src/tree_sitter/parser.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  TSLexer lexer;
  const char *input;
  size_t position;
  size_t length;
  size_t end;
} TestInput;

static bool mock_eof(const TSLexer *lexer) {
  const TestInput *input = (const TestInput *)lexer;
  return input->position == input->length;
}

static void mock_read(TSLexer *lexer) {
  TestInput *input = (TestInput *)lexer;
  int32_t c =
    mock_eof(lexer) ? 0 : (unsigned char)input->input[input->position];
  lexer->lookahead = c == 0xff ? -1 : c;
}

static void mock_advance(TSLexer *lexer, bool skip) {
  (void)skip;
  TestInput *input = (TestInput *)lexer;
  assert(!mock_eof(lexer));
  input->position++;
  mock_read(lexer);
}

static void mock_mark_end(TSLexer *lexer) {
  TestInput *input = (TestInput *)lexer;
  input->end = input->position;
}

static unsigned allocation_count, failure;

static void *test_realloc(void *data, size_t size) {
  return ++allocation_count == failure ? NULL : realloc(data, size);
}

static void *test_calloc(size_t count, size_t size) {
  return ++allocation_count == failure ? NULL : calloc(count, size);
}

#define ts_realloc test_realloc
#define ts_calloc test_calloc
#include "../src/scanner.c"

static void test_nul_before_line_end(void) {
  TestInput input = {
    .lexer =
      {.lookahead = 'a',
        .advance = mock_advance,
        .eof = mock_eof,
        .mark_end = mock_mark_end},
    .input = "a\0b\rc",
    .length = 5,
  };
  const bool valid[INVALID + 1] = {[PARAGRAPH] = true, [TEXT] = true};
  void *scanner = tree_sitter_markdown_external_scanner_create();
  assert(
    tree_sitter_markdown_external_scanner_scan(scanner, &input.lexer, valid)
  );
  assert(input.lexer.result_symbol == PARAGRAPH);
  assert(input.end == 0);
  char bytes[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
  unsigned length =
    tree_sitter_markdown_external_scanner_serialize(scanner, bytes);
  assert(length <= sizeof(bytes));
  for (int i = 0; i < 2; i++) {
    input.position = 0;
    input.lexer.lookahead = 'a';
    assert(
      tree_sitter_markdown_external_scanner_scan(scanner, &input.lexer, valid)
    );
    assert(input.lexer.result_symbol == TEXT);
    assert(input.end == 3);
    tree_sitter_markdown_external_scanner_deserialize(scanner, bytes, length);
  }
  tree_sitter_markdown_external_scanner_destroy(scanner);
}

static void test_failed_allocation_preserves_state(void) {
  const char *source =
    "[*a*][b] and **more**\n`a ``b`` user@b.c [^n] $x$\n\n[b]: /u\n[^n]: note";
  const bool valid[INVALID + 1] = {[PARAGRAPH] = true};
  Scanner scanner = {0};
  unsigned total = 0;
  for (failure = 0; failure <= total; failure++) {
    TestInput input = {
      .lexer =
        {.lookahead = source[0],
          .advance = mock_advance,
          .eof = mock_eof,
          .mark_end = mock_mark_end},
      .input = source,
      .length = strlen(source)
    };
    Scanner next = scanner;
    allocation_count = 0;
    bool ok =
      tree_sitter_markdown_external_scanner_scan(&next, &input.lexer, valid);
    if (!failure) {
      assert(ok);
      total = allocation_count;
      assert(total);
    } else {
      assert(!ok);
      assert(!next.state.pending && !next.state.indexed);
    }
  }
  failure = 0;
}

static void
expect_tokens(const char *source, const Kind *expected, unsigned count) {
  bool valid[INVALID + 1];
  memset(valid, true, sizeof(valid));
  TestInput input = {
    .lexer =
      {.advance = mock_advance, .eof = mock_eof, .mark_end = mock_mark_end},
    .input = source,
    .length = strlen(source)
  };
  void *scanner = tree_sitter_markdown_external_scanner_create();
  char bytes[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
  unsigned found = 0;
  for (size_t start = 0;; start = input.end) {
    input.position = input.end = start;
    mock_read(&input.lexer);
    if (!tree_sitter_markdown_external_scanner_scan(
          scanner,
          &input.lexer,
          valid
        ))
      break;
    if (input.end > start && input.lexer.result_symbol != BLANK) {
      assert(found < count);
      assert(input.lexer.result_symbol == expected[found++]);
    }
    unsigned length =
      tree_sitter_markdown_external_scanner_serialize(scanner, bytes);
    assert(length <= sizeof(bytes));
    tree_sitter_markdown_external_scanner_deserialize(scanner, bytes, length);
  }
  assert(found == count);
  assert(input.end == input.length);
  tree_sitter_markdown_external_scanner_destroy(scanner);
}

#define EXPECT_TOKENS(source, ...) \
  do { \
    const Kind expected[] = {__VA_ARGS__}; \
    expect_tokens(source, expected, sizeof(expected) / sizeof(*expected)); \
  } while (0)

static void test_undecodable_bytes_keep_the_open_block(void) {
  EXPECT_TOKENS(
    "~~~\n\xff\xff\na\n~~~",
    CODE_FENCE,
    NEWLINE,
    INVALID,
    NEWLINE,
    CODE_TEXT,
    NEWLINE,
    CODE_FENCE
  );
}

static void test_definition_after_undecodable_byte_is_found(void) {
  EXPECT_TOKENS(
    "[a]\n\n\xff\n\n[a]: b",
    LINK_OPEN,
    TEXT,
    LINK_CLOSE,
    INVALID,
    OPEN_LABEL,
    LINK_LABEL,
    CLOSE_LABEL,
    COLON,
    LINK_DESTINATION
  );
}

static void test_excess_nesting_is_confined_to_its_line(void) {
  char source[TREE_SITTER_SERIALIZATION_BUFFER_SIZE + 8];
  memset(source, '>', sizeof(source));
  memcpy(source + sizeof(source) - 4, "\n\na", 4);
  unsigned depth = 0;
  Kind expected[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
  while (
    depth + HEADER_SIZE + MIN_QUEUE < TREE_SITTER_SERIALIZATION_BUFFER_SIZE
  )
    expected[depth++] = BLOCK_QUOTE_MARKER;
  expected[depth++] = INVALID;
  expected[depth++] = TEXT;
  expect_tokens(source, expected, depth);
}

static void test_parser_goes_back_into_a_list_that_has_ended(void) {
  const bool valid[INVALID + 1] = {[CLOSE_LIST] = true, [ITEM] = true};
  TestInput input = {
    .lexer =
      {.lookahead = 'a',
        .advance = mock_advance,
        .eof = mock_eof,
        .mark_end = mock_mark_end},
    .input = "a",
    .length = 1
  };
  void *scanner = tree_sitter_markdown_external_scanner_create();
  assert(
    !tree_sitter_markdown_external_scanner_scan(scanner, &input.lexer, valid)
  );
  tree_sitter_markdown_external_scanner_destroy(scanner);
}

static void test_cut_definition_goes_on_in_other_text(void) {
  enum { LINES = 300 };
  char source[4 * LINES + 9] = "> [";
  for (size_t line = 0; line < LINES; line++)
    memcpy(source + 3 + 4 * line, "a\n> ", 4);
  memcpy(source + 3 + 4 * LINES, "]: b", 5);
  bool valid[INVALID + 1];
  memset(valid, true, sizeof(valid));
  TestInput input = {
    .lexer =
      {.advance = mock_advance, .eof = mock_eof, .mark_end = mock_mark_end},
    .input = source,
    .length = strlen(source)
  };
  Scanner scanner = {0};
  do {
    input.position = input.end;
    mock_read(&input.lexer);
    assert(
      tree_sitter_markdown_external_scanner_scan(&scanner, &input.lexer, valid)
    );
  } while (scanner.state.pending || !scanner.state.saved);
  memset(source + input.end, 'a', input.length - input.end);
  const Kind expected[] = {MORE, LINK_LABEL, CLOSE_LABEL, PARAGRAPH, TEXT};
  for (size_t i = 0; i < sizeof(expected) / sizeof(*expected); i++) {
    input.position = input.end;
    mock_read(&input.lexer);
    assert(
      tree_sitter_markdown_external_scanner_scan(&scanner, &input.lexer, valid)
    );
    assert(input.lexer.result_symbol == expected[i]);
  }
  assert(input.end == input.length);
}

int main(void) {
  test_nul_before_line_end();
  test_failed_allocation_preserves_state();
  test_undecodable_bytes_keep_the_open_block();
  test_definition_after_undecodable_byte_is_found();
  test_excess_nesting_is_confined_to_its_line();
  test_parser_goes_back_into_a_list_that_has_ended();
  test_cut_definition_goes_on_in_other_text();
  return 0;
}

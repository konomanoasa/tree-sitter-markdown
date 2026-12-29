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

static size_t advances;

static void mock_advance(TSLexer *lexer, bool skip) {
  (void)skip;
  TestInput *input = (TestInput *)lexer;
  assert(!mock_eof(lexer));
  input->position++;
  advances++;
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

#ifdef TREE_SITTER_REUSE_ALLOCATOR
void *(*ts_current_calloc)(size_t, size_t) = test_calloc;
void *(*ts_current_realloc)(void *, size_t) = test_realloc;
void (*ts_current_free)(void *) = free;
#else
#define ts_realloc test_realloc
#define ts_calloc test_calloc
#endif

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
  const bool valid[TOKEN_COUNT] = {[PARAGRAPH] = true, [TEXT] = true};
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

static void expect_failed_allocations_to_preserve_state(
  const Scanner *scanner,
  const TestInput *input,
  const bool *valid
) {
  unsigned total = 0;
  for (failure = 0; failure <= total; failure++) {
    TestInput attempt = *input;
    Scanner next = *scanner;
    char before[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
    char after[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
    unsigned length =
      tree_sitter_markdown_external_scanner_serialize(&next, before);
    allocation_count = 0;
    bool ok =
      tree_sitter_markdown_external_scanner_scan(&next, &attempt.lexer, valid);
    if (!failure) {
      assert(ok);
      total = allocation_count;
      assert(total);
    } else {
      assert(!ok);
      assert(
        tree_sitter_markdown_external_scanner_serialize(&next, after) == length
      );
      assert(!memcmp(before, after, length));
    }
  }
  failure = 0;
}

static void test_failed_allocation_preserves_state(void) {
  const char *paragraph =
    "[*a*][b] and **more**\n`a ``b`` user@b.c [^n] $x$\n\n[b]: /u\n[^n]: note";
  const bool paragraph_valid[TOKEN_COUNT] = {[PARAGRAPH] = true};
  TestInput input = {
    .lexer =
      {.lookahead = paragraph[0],
        .advance = mock_advance,
        .eof = mock_eof,
        .mark_end = mock_mark_end},
    .input = paragraph,
    .length = strlen(paragraph)
  };
  Scanner scanner = {0};
  expect_failed_allocations_to_preserve_state(
    &scanner,
    &input,
    paragraph_valid
  );

  const char *declaration = "<!A\nb\n";
  const size_t line_break = 5;
  bool valid[TOKEN_COUNT];
  memset(valid, true, sizeof(valid));
  input = (TestInput){
    .lexer =
      {.advance = mock_advance, .eof = mock_eof, .mark_end = mock_mark_end},
    .input = declaration,
    .length = strlen(declaration)
  };
  while (input.end < line_break) {
    input.position = input.end;
    mock_read(&input.lexer);
    assert(
      tree_sitter_markdown_external_scanner_scan(&scanner, &input.lexer, valid)
    );
  }
  assert(input.end == line_break && scanner.state.html.mode != H_DATA);
  input.position = input.end;
  mock_read(&input.lexer);
  expect_failed_allocations_to_preserve_state(&scanner, &input, valid);
}

static void
expect_tokens(const char *source, const Kind *expected, unsigned count) {
  bool valid[TOKEN_COUNT];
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

static void test_markup_delimiters(void) {
  EXPECT_TOKENS(
    "<!DOCTYPE html PUBLIC 'p' \"s\">",
    LT,
    BANG,
    DOCTYPE_KEYWORD,
    DOCTYPE_NAME,
    DOCTYPE_PUBLIC,
    SINGLE_QUOTE,
    DOCTYPE_IDENTIFIER_TEXT,
    SINGLE_QUOTE,
    DOUBLE_QUOTE,
    DOCTYPE_IDENTIFIER_TEXT,
    DOUBLE_QUOTE,
    GT
  );
  EXPECT_TOKENS(
    "<div><!D x><?p?><![CDATA[x]]><br/></div>",
    LT,
    TAG_NAME,
    GT,
    LT,
    BANG,
    DECLARATION_KEYWORD,
    DECLARATION_TEXT,
    GT,
    LT,
    QUESTION,
    PROCESSING_TARGET,
    QUESTION,
    GT,
    LT,
    BANG,
    OPEN_LABEL,
    CDATA_KEYWORD,
    OPEN_LABEL,
    CDATA_TEXT,
    CLOSE_LABEL,
    CLOSE_LABEL,
    GT,
    LT,
    TAG_NAME,
    SLASH,
    GT,
    LT,
    SLASH,
    TAG_NAME,
    GT
  );
}

static void test_numeric_reference_prefixes(void) {
  EXPECT_TOKENS(
    "&#65;&#x0041;&#X41;",
    DECIMAL_REFERENCE,
    REFERENCE_DIGITS,
    SEMICOLON,
    LOWER_HEX_REFERENCE,
    REFERENCE_DIGITS,
    SEMICOLON,
    UPPER_HEX_REFERENCE,
    REFERENCE_DIGITS,
    SEMICOLON
  );
}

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
    DESTINATION_TEXT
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
  const bool valid[TOKEN_COUNT] = {[CLOSE_LIST] = true, [ITEM] = true};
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
  bool valid[TOKEN_COUNT];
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

static void
test_distinct_backtick_runs_do_not_rescan_the_tail_after_a_cut(void) {
  enum {
    WIDTHS = 1024,
    ESCAPES = 8,
    LENGTH = 1 + WIDTHS * (WIDTHS + 1) / 2 + 2 * ESCAPES * WIDTHS
  };
  static char source[LENGTH + 1] = "a";
  static Kind expected[WIDTHS * (1 + ESCAPES)];
  size_t pos = 1;
  unsigned count = 0;
  for (unsigned width = WIDTHS; width; width--) {
    memset(source + pos, '`', width);
    pos += width;
    expected[count++] = TEXT;
    for (unsigned i = 0; i < ESCAPES; i++) {
      source[pos++] = '\\';
      source[pos++] = '\\';
      expected[count++] = BACKSLASH_ESCAPE;
    }
  }
  advances = 0;
  expect_tokens(source, expected, count);
  assert(advances < 8 * LENGTH);
}

static void test_inline_attributes_do_not_rescan_the_tail_after_a_cut(void) {
  enum { ATTRIBUTES = 2000, LENGTH = 4 + ATTRIBUTES * 6 + 1 };
  char source[LENGTH + 1] = "a <i";
  Kind expected[4 + ATTRIBUTES * 5] = {TEXT, LT, TAG_NAME};
  unsigned count = 3;
  for (unsigned i = 0; i < ATTRIBUTES; i++) {
    memcpy(source + 4 + i * 6, " k='v'", 6);
    expected[count++] = ATTRIBUTE_NAME_BEFORE_EQUALS;
    expected[count++] = EQUALS;
    expected[count++] = SINGLE_QUOTE;
    expected[count++] = ATTRIBUTE_TEXT;
    expected[count++] = SINGLE_QUOTE;
  }
  source[LENGTH - 1] = '>';
  expected[count++] = GT;
  advances = 0;
  expect_tokens(source, expected, count);
  assert(advances < 8 * LENGTH);
}

static void expect_bounded_reads(const char *source, size_t length) {
  bool valid[TOKEN_COUNT];
  memset(valid, true, sizeof(valid));
  TestInput input = {
    .lexer =
      {.advance = mock_advance, .eof = mock_eof, .mark_end = mock_mark_end},
    .input = source,
    .length = length
  };
  Scanner scanner = {0};
  advances = 0;
  while (input.end < length) {
    input.position = input.end;
    mock_read(&input.lexer);
    assert(
      tree_sitter_markdown_external_scanner_scan(&scanner, &input.lexer, valid)
    );
  }
  assert(advances < 8 * length);
}

static void
test_references_in_link_targets_and_fence_info_have_bounded_reads(void) {
  static const char *const cases[][2] =
    {{"[x](", ")"}, {"[x]: u '", "'"}, {"~~~", "\n~~~"}};
  enum { REFERENCES = 4000 };
  char source[5 * REFERENCES + 16];
  for (size_t i = 0; i < COUNT(cases); i++) {
    size_t start = strlen(cases[i][0]), end = start + 5 * REFERENCES;
    memcpy(source, cases[i][0], start);
    for (size_t pos = start; pos < end; pos += 5)
      memcpy(source + pos, "&amp;", 5);
    size_t suffix = strlen(cases[i][1]);
    memcpy(source + end, cases[i][1], suffix);
    expect_bounded_reads(source, end + suffix);
  }
}

static void test_unclosed_tick_math_is_not_searched_again_after_a_cut(void) {
  enum { UNITS = 8000, LENGTH = 4 * UNITS };
  static char source[LENGTH];
  for (size_t i = 0; i < UNITS; i++) memcpy(source + 4 * i, "$`a ", 4);
  expect_bounded_reads(source, LENGTH);
}

static void test_opening_a_starred_list_leaves_the_later_text_unread(void) {
  enum { UNITS = 2000, LENGTH = 8 * UNITS };
  static char source[LENGTH];
  for (size_t i = 0; i < UNITS; i++) memcpy(source + 8 * i, "* a\n\nb\n\n", 8);
  expect_bounded_reads(source, LENGTH);
}

static void test_items_that_end_together_share_the_blank_lines_read(void) {
  enum { ITEMS = 400, LENGTH = 4 * ITEMS };
  static char source[LENGTH];
  for (size_t i = 0; i < ITEMS; i++) memcpy(source + 3 * i, "1. ", 3);
  memset(source + 3 * ITEMS, '\n', ITEMS);
  expect_bounded_reads(source, LENGTH);
}

int main(void) {
  test_markup_delimiters();
  test_numeric_reference_prefixes();
  test_nul_before_line_end();
  test_failed_allocation_preserves_state();
  test_undecodable_bytes_keep_the_open_block();
  test_definition_after_undecodable_byte_is_found();
  test_excess_nesting_is_confined_to_its_line();
  test_parser_goes_back_into_a_list_that_has_ended();
  test_cut_definition_goes_on_in_other_text();
  test_distinct_backtick_runs_do_not_rescan_the_tail_after_a_cut();
  test_inline_attributes_do_not_rescan_the_tail_after_a_cut();
  test_references_in_link_targets_and_fence_info_have_bounded_reads();
  test_unclosed_tick_math_is_not_searched_again_after_a_cut();
  test_opening_a_starred_list_leaves_the_later_text_unread();
  test_items_that_end_together_share_the_blank_lines_read();
  return 0;
}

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

static void expect_failed_allocations_to_preserve_state(const char *source) {
  bool valid[TOKEN_COUNT];
  memset(valid, true, sizeof(valid));
  TestInput input = {
    .lexer =
      {.advance = mock_advance, .eof = mock_eof, .mark_end = mock_mark_end},
    .input = source,
    .length = strlen(source)
  };
  Scanner scanner = {0};
  while (input.end < input.length) {
    input.position = input.end;
    mock_read(&input.lexer);
    const TestInput start = input;
    const Scanner before = scanner;
    allocation_count = 0;
    assert(
      tree_sitter_markdown_external_scanner_scan(&scanner, &input.lexer, valid)
    );
    const unsigned total = allocation_count;
    char expected[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
    char actual[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
    unsigned length = tree_sitter_markdown_external_scanner_serialize(
      (void *)&before,
      expected
    );
    for (failure = 1; failure <= total; failure++) {
      TestInput attempt = start;
      Scanner next = before;
      allocation_count = 0;
      assert(!tree_sitter_markdown_external_scanner_scan(
        &next,
        &attempt.lexer,
        valid
      ));
      assert(
        tree_sitter_markdown_external_scanner_serialize(&next, actual) == length
      );
      assert(!memcmp(expected, actual, length));
    }
    failure = 0;
  }
}

static void test_failed_allocation_preserves_state(void) {
  expect_failed_allocations_to_preserve_state(
    "[*a*][b] and **more**\n`a ``b`` user@b.c [^n] $x$\n\n[b]: /u\n[^n]: note"
  );
  expect_failed_allocations_to_preserve_state("<!A\nb\n");
}

static void test_failed_allocation_preserves_state_after_a_full_state(void) {
  enum { ESCAPES = 600, DEPTH = 2000, TEXT_LENGTH = 9000 };
  static char source[2 * ESCAPES + 2 * DEPTH + TEXT_LENGTH + 1];
  memset(source, '\\', 2 * ESCAPES);
  memset(source + 2 * ESCAPES, '*', 2 * DEPTH + 1);
  memset(source + 2 * ESCAPES + 2 * DEPTH + 1, 'a', TEXT_LENGTH - 1);
  source[2 * ESCAPES + DEPTH] = 'a';
  expect_failed_allocations_to_preserve_state(source);
}

static void test_failed_allocation_in_a_cut_definition_preserves_state(void) {
  enum { LINES = 300, DESTINATION = 2000 };
  static char source[3 + 4 * LINES + 5 + DESTINATION + 2] = "> [";
  char *end = source + 3;
  for (size_t line = 0; line < LINES; line++, end += 4) memcpy(end, "a\n> ", 4);
  memcpy(end, "b]: <", 5);
  memset(end + 5, 'u', DESTINATION);
  end[5 + DESTINATION] = '>';
  expect_failed_allocations_to_preserve_state(source);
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

enum {
  MAX_DEPTH = TREE_SITTER_SERIALIZATION_BUFFER_SIZE - HEADER_SIZE - MIN_QUEUE
};

static void test_the_innermost_of_the_deepest_lists_takes_another_item(void) {
  char source[4 * MAX_DEPTH + 5];
  Kind expected[2 * MAX_DEPTH + 5];
  unsigned count = 0;
  for (size_t i = 0; i < MAX_DEPTH; i++) {
    memcpy(source + 2 * i, "- ", 2);
    if (i) expected[count++] = LIST;
    expected[count++] = LIST_MARKER;
  }
  memset(source + 2 * MAX_DEPTH, ' ', 2 * MAX_DEPTH);
  memcpy(source + 2 * MAX_DEPTH, "a\n", 2);
  memcpy(source + 4 * MAX_DEPTH, "- b", 4);
  const Kind rest[] = {PARAGRAPH, TEXT, ITEM, LIST_MARKER, PARAGRAPH, TEXT};
  memcpy(expected + count, rest, sizeof(rest));
  expect_tokens(source, expected, count + COUNT(rest));
}

static char *append(char *end, const char *text) {
  const size_t length = strlen(text);
  memcpy(end, text, length + 1);
  return end + length;
}

static void test_the_deepest_quotes_go_on_in_the_next_lines(void) {
  static const char *const texts[] = {"\v\n", "a\n", "b"};
  static const Kind kinds[][2] =
    {{CONTINUED_QUOTE}, {TEXT, SOFT_LINE_BREAK}, {TEXT}};
  char source[COUNT(texts) * (MAX_DEPTH + 2)];
  Kind expected[COUNT(texts) * (MAX_DEPTH + 2)];
  char *end = source;
  unsigned count = 0;
  for (size_t i = 0; i < COUNT(texts); i++) {
    memset(end, '>', MAX_DEPTH);
    end = append(end + MAX_DEPTH, texts[i]);
    for (size_t j = 0; j < MAX_DEPTH; j++)
      expected[count++] = BLOCK_QUOTE_MARKER;
    for (size_t j = 0; j < 2 && kinds[i][j]; j++)
      expected[count++] = kinds[i][j];
  }
  expect_tokens(source, expected, count);
}

static void test_excess_nesting_is_confined_to_its_line(void) {
  char source[MAX_DEPTH + 5];
  memset(source, '>', MAX_DEPTH + 1);
  memcpy(source + MAX_DEPTH + 1, "\n\na", 4);
  Kind expected[MAX_DEPTH + 2];
  for (unsigned i = 0; i < MAX_DEPTH; i++) expected[i] = BLOCK_QUOTE_MARKER;
  expected[MAX_DEPTH] = INVALID;
  expected[MAX_DEPTH + 1] = TEXT;
  expect_tokens(source, expected, COUNT(expected));
}

static void test_text_after_excess_nesting_inside_a_tag_is_read_anew(void) {
  // The match table needs two bytes.
  enum { DEPTH = MAX_DEPTH - 2, SPANS = 23 };
  static const char label[] = "[b]\n\n", tag[] = "<a b='\n";
  static const char value[] = "'>[a]";
  static const char rest[] = "\n\n<i>[b] [c]\n\n[b]: d";
  char source
    [sizeof(label) +
      2 * DEPTH +
      4 * SPANS +
      sizeof(tag) +
      sizeof(value) +
      sizeof(rest)];
  Kind expected[DEPTH + 2 * SPANS + 32] = {LINK_OPEN, TEXT, LINK_CLOSE};
  unsigned count = 3;
  char *end = append(source, label);
  for (size_t i = 0; i < DEPTH; i++) {
    *end++ = '>';
    expected[count++] = BLOCK_QUOTE_MARKER;
  }
  for (size_t i = 0; i < SPANS; i++) {
    end = append(end, "*a ");
    expected[count++] = EM_OPEN;
    expected[count++] = TEXT;
  }
  end = append(end, tag);
  for (size_t i = 0; i < DEPTH; i++) *end++ = '>';
  end = append(end, value);
  for (size_t i = 0; i < SPANS; i++) *end++ = '*';
  append(end, rest);
  const Kind kinds[] = {
    LT,
    TAG_NAME,
    ATTRIBUTE_NAME_BEFORE_EQUALS,
    EQUALS,
    SINGLE_QUOTE,
    ATTRIBUTE_TEXT,
    INVALID,
    LT,
    TAG_NAME,
    GT,
    LINK_OPEN,
    TEXT,
    LINK_CLOSE,
    TEXT,
    OPEN_LABEL,
    LINK_LABEL,
    CLOSE_LABEL,
    COLON,
    DESTINATION_TEXT
  };
  memcpy(expected + count, kinds, sizeof(kinds));
  expect_tokens(source, expected, count + COUNT(kinds));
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

static void test_margin_after_a_marker_is_not_skipped_past_the_end(void) {
  bool valid[TOKEN_COUNT];
  memset(valid, true, sizeof(valid));
  TestInput input = {
    .lexer =
      {.advance = mock_advance, .eof = mock_eof, .mark_end = mock_mark_end},
    .input = "-   a",
    .length = 5
  };
  Scanner scanner = {0};
  const Kind expected[] = {LIST, LIST_MARKER, CLOSE_ITEM};
  for (size_t i = 0; i < COUNT(expected); i++) {
    input.position = input.end;
    mock_read(&input.lexer);
    assert(
      tree_sitter_markdown_external_scanner_scan(&scanner, &input.lexer, valid)
    );
    assert(input.lexer.result_symbol == expected[i]);
    if (expected[i] == LIST_MARKER) input.length = input.end;
  }
  assert(input.end == input.length);
}

static void expect_tokens_after_cut(
  const char *source,
  const char *other,
  const Kind *expected,
  unsigned count
) {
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
  input.input = other;
  for (unsigned i = 0; i < count; i++) {
    input.position = input.end;
    mock_read(&input.lexer);
    assert(
      tree_sitter_markdown_external_scanner_scan(&scanner, &input.lexer, valid)
    );
    assert(input.lexer.result_symbol == expected[i]);
  }
  assert(input.end == input.length);
}

static void test_cut_definition_goes_on_in_other_text(void) {
  enum { LINES = 300 };
  char source[4 * LINES + 9] = "> [", other[sizeof(source)] = {0};
  for (size_t line = 0; line < LINES; line++)
    memcpy(source + 3 + 4 * line, "a\n> ", 4);
  memcpy(source + 3 + 4 * LINES, "]: b", 5);
  memset(other, 'a', strlen(source));
  const Kind expected[] = {MORE, LINK_LABEL, CLOSE_LABEL, PARAGRAPH, TEXT};
  expect_tokens_after_cut(source, other, expected, COUNT(expected));
}

static void test_cut_strong_emphasis_ends_at_one_mark_in_other_text(void) {
  enum { ESCAPES = 600, CLOSE = 2 + 2 * ESCAPES };
  char source[CLOSE + 3] = "**", other[sizeof(source)] = {0};
  memset(source + 2, '\\', 2 * ESCAPES);
  memcpy(source + CLOSE, "**", 2);
  memset(other, 'a', strlen(source));
  other[CLOSE] = '*';
  const Kind expected[] = {MORE, TEXT, EM_CLOSE, TEXT};
  expect_tokens_after_cut(source, other, expected, COUNT(expected));
}

static void test_text_cut_in_a_run_goes_on_at_tildes_in_other_text(void) {
  // The queue cuts after the first delimiter.
  enum { RUN = 954, TAIL = 16 };
  char source[RUN + 7 + TAIL + 1] = {0}, other[sizeof(source)] = {0};
  memset(source, '\\', sizeof(source) - 1);
  memcpy(source + RUN, "***a***", 7);
  memset(other, 'a', sizeof(other) - 1);
  memcpy(other + RUN + 1, "~a~~aa~", 7);
  const Kind expected[] = {MORE, STRIKE_OPEN, TEXT, STRIKE_CLOSE, TEXT};
  expect_tokens_after_cut(source, other, expected, COUNT(expected));
}

static void test_cut_link_ends_inside_a_target_in_other_text(void) {
  static const char start[] = "[^a]: b\n\n[", end[] = "[^a]](u)";
  enum { ESCAPES = 600, CLOSE = sizeof(start) - 1 + 2 * ESCAPES + 4 };
  char source[CLOSE + 5] = {0}, other[sizeof(source)] = {0};
  memset(source, '\\', CLOSE);
  memcpy(source, start, sizeof(start) - 1);
  append(source + CLOSE - 4, end);
  memset(other, 'a', CLOSE);
  append(other + CLOSE - 6, "[^a](bbbb)");
  const Kind expected[] = {MORE, TEXT};
  expect_tokens_after_cut(source, other, expected, COUNT(expected));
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
  test_failed_allocation_preserves_state_after_a_full_state();
  test_failed_allocation_in_a_cut_definition_preserves_state();
  test_undecodable_bytes_keep_the_open_block();
  test_definition_after_undecodable_byte_is_found();
  test_the_innermost_of_the_deepest_lists_takes_another_item();
  test_the_deepest_quotes_go_on_in_the_next_lines();
  test_excess_nesting_is_confined_to_its_line();
  test_text_after_excess_nesting_inside_a_tag_is_read_anew();
  test_parser_goes_back_into_a_list_that_has_ended();
  test_margin_after_a_marker_is_not_skipped_past_the_end();
  test_cut_definition_goes_on_in_other_text();
  test_cut_strong_emphasis_ends_at_one_mark_in_other_text();
  test_text_cut_in_a_run_goes_on_at_tildes_in_other_text();
  test_cut_link_ends_inside_a_target_in_other_text();
  test_distinct_backtick_runs_do_not_rescan_the_tail_after_a_cut();
  test_inline_attributes_do_not_rescan_the_tail_after_a_cut();
  test_references_in_link_targets_and_fence_info_have_bounded_reads();
  test_unclosed_tick_math_is_not_searched_again_after_a_cut();
  test_opening_a_starred_list_leaves_the_later_text_unread();
  test_items_that_end_together_share_the_blank_lines_read();
  return 0;
}

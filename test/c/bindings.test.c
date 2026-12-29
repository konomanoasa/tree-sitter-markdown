#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tree_sitter/api.h>
#include <tree_sitter/tree-sitter-markdown.h>

static TSQuery *load_highlights(const TSLanguage *language, const char *path) {
  FILE *file = fopen(path, "rb");
  assert(file);
  assert(fseek(file, 0, SEEK_END) == 0);
  long size = ftell(file);
  assert(size > 0 && (unsigned long)size <= UINT32_MAX);
  rewind(file);
  char *source = malloc((size_t)size);
  assert(source);
  assert(fread(source, 1, (size_t)size, file) == (size_t)size);
  fclose(file);

  uint32_t offset;
  TSQueryError error;
  TSQuery *query =
    ts_query_new(language, source, (uint32_t)size, &offset, &error);
  free(source);
  assert(query);
  return query;
}

static void
check_language(const TSLanguage *language, const char *name, const char *path) {
  assert(language);
  const char *actual = ts_language_name(language);
  assert(actual && strcmp(actual, name) == 0);
  TSParser *parser = ts_parser_new();
  assert(parser);
  assert(ts_parser_set_language(parser, language));
  TSTree *tree = ts_parser_parse_string(parser, NULL, "", 0);
  assert(tree);
  TSNode root = ts_tree_root_node(tree);
  assert(!ts_node_is_null(root));

  TSQuery *query = load_highlights(language, path);
  TSQueryCursor *cursor = ts_query_cursor_new();
  assert(cursor);
  ts_query_cursor_exec(cursor, query, root);
  TSQueryMatch match;
  while (ts_query_cursor_next_match(cursor, &match)) {
  }

  ts_query_cursor_delete(cursor);
  ts_query_delete(query);
  ts_tree_delete(tree);
  ts_parser_delete(parser);
  puts(name);
}

int main(int argc, char **argv) {
  assert(argc == 2);
  check_language(tree_sitter_markdown(), "markdown", argv[1]);
  return 0;
}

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

int main(int argc, char **argv) {
  assert(argc == 2);
  const char source[] = "# Title";
  const TSLanguage *language = tree_sitter_markdown();
  TSParser *parser = ts_parser_new();
  assert(ts_parser_set_language(parser, language));
  TSTree *tree =
    ts_parser_parse_string(parser, NULL, source, sizeof(source) - 1);
  assert(tree);
  TSNode root = ts_tree_root_node(tree);
  assert(strcmp(ts_node_type(root), "document") == 0);
  assert(!ts_node_has_error(root));
  assert(ts_node_start_byte(root) == 0);
  assert(ts_node_end_byte(root) == sizeof(source) - 1);

  TSQuery *query = load_highlights(language, argv[1]);
  TSQueryCursor *cursor = ts_query_cursor_new();
  ts_query_cursor_exec(cursor, query, root);
  TSQueryMatch match;
  uint32_t index;
  unsigned count = 0;
  const uint32_t ranges[][2] = {{0, 1}, {2, 7}};
  while (ts_query_cursor_next_capture(cursor, &match, &index)) {
    TSQueryCapture capture = match.captures[index];
    uint32_t length;
    const char *name =
      ts_query_capture_name_for_id(query, capture.index, &length);
    if (length != 14 || memcmp(name, "markup.heading", length) != 0) continue;
    assert(count < 2);
    assert(ts_node_start_byte(capture.node) == ranges[count][0]);
    assert(ts_node_end_byte(capture.node) == ranges[count][1]);
    ++count;
  }
  assert(count == 2);

  ts_query_cursor_delete(cursor);
  ts_query_delete(query);
  ts_tree_delete(tree);
  ts_parser_delete(parser);
  puts("Parsed markdown and captured markup.heading.");
  return 0;
}

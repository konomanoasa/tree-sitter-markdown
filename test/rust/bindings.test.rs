use konomanoasa_tree_sitter_markdown as grammar;
use tree_sitter::{Parser, Query, QueryCursor, StreamingIterator};

#[test]
fn parses_empty_input_and_runs_highlights() {
  let language = grammar::LANGUAGE.into();
  let mut parser = Parser::new();
  parser.set_language(&language).unwrap();
  assert_eq!(language.name(), Some("markdown"));
  let tree = parser.parse("", None).unwrap();
  let root = tree.root_node();
  assert!(!grammar::NODE_TYPES.trim().is_empty());

  let query = Query::new(&language, grammar::HIGHLIGHTS_QUERY).unwrap();
  let mut cursor = QueryCursor::new();
  let mut matches = cursor.matches(&query, root, b"".as_slice());
  while matches.next().is_some() {}
}

import markdown from "@konomanoasa/tree-sitter-markdown";
import Parser from "tree-sitter";

export function createParser() {
  const parser = new Parser();
  parser.setLanguage(markdown);
  return parser;
}

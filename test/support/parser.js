import Parser from "tree-sitter";
import language from "../../bindings/node/index.js";

export function createParser() {
  const parser = new Parser();
  parser.setLanguage(language);
  return parser;
}

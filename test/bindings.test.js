import assert from "node:assert/strict";
import { test } from "node:test";
import language from "@konomanoasa/tree-sitter-markdown";
import Parser from "tree-sitter";

test("Node.js exposes the Markdown grammar, node metadata and highlights", () => {
  const parser = new Parser();
  parser.setLanguage(language);
  assert.equal(parser.getLanguage(), language);
  const source = "# Title";
  const root = parser.parse(source).rootNode;
  assert.equal(root.type, "document");
  assert.equal(root.hasError, false);
  assert.equal(root.text, source);
  assert.ok(
    language.nodeTypeInfo.some((n) => n.named && n.type === "atx_heading"),
  );
  const query = new Parser.Query(language, language.HIGHLIGHTS_QUERY);
  assert.deepEqual(
    query
      .captures(root)
      .filter((c) => c.name === "markup.heading")
      .map((c) => c.node.text),
    ["#", "Title"],
  );
});

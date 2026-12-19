import assert from "node:assert/strict";
import {
  mkdirSync,
  mkdtempDisposableSync,
  readFileSync,
  writeFileSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import language from "@konomanoasa/tree-sitter-markdown";
import Parser from "tree-sitter";
import { root, runTreeSitter } from "../scripts/tree-sitter.js";
import { createParser } from "./support/parser.js";

test("The CLI accepts the Markdown highlight query and its capture names", () => {
  using scratch = mkdtempDisposableSync(join(tmpdir(), "markdown-highlight-"));
  const sample = join(scratch.path, "sample.md");
  const captures = join(scratch.path, "captures.txt");
  const config = join(scratch.path, "config.json");
  const library = join(scratch.path, "lib");
  mkdirSync(library);
  const settings = JSON.parse(
    readFileSync(join(root, ".tsqueryrc.json"), "utf8"),
  );
  writeFileSync(
    captures,
    `${Object.keys(settings.valid_captures.highlights).join("\n")}\n`,
  );
  writeFileSync(config, JSON.stringify({ "parser-directories": [] }));
  writeFileSync(sample, "# Heading\n");
  const result = runTreeSitter(
    [
      "highlight",
      "--check",
      "--grammar-path",
      root,
      "--config-path",
      config,
      "--captures-path",
      captures,
      sample,
    ],
    { env: { TREE_SITTER_LIBDIR: library, TREE_SITTER_DIR: scratch.path } },
  );
  assert.ifError(result.error);
  assert.equal(result.status, 0, result.stderr);
  assert.doesNotMatch(result.stderr, /Non-standard highlight captures/);
});

const query = new Parser.Query(language, language.HIGHLIGHTS_QUERY);

function captures(tree) {
  const leaves = new Map();
  for (const { node, name } of query.captures(tree.rootNode)) {
    assert.equal(node.childCount, 0, node.type);
    leaves.set(node.startIndex, [node.text, name]);
  }
  return [...leaves.values()];
}

test("Only syntax delimiters capture stars outside literal code", () => {
  const tree = createParser().parse("* *a* and `*b*` c*");
  assert.deepEqual(captures(tree), [
    ["*", "markup.list"],
    ["*", "punctuation.delimiter"],
    ["a", "markup.italic"],
    ["*", "punctuation.delimiter"],
    ["`", "punctuation.delimiter"],
    ["*b*", "markup.raw"],
    ["`", "punctuation.delimiter"],
  ]);
});

test("Only an image marker gets special punctuation before a bracket", () => {
  const tree = createParser().parse("![a](u) \\![b](v) ![c] `![d](w)`");
  assert.deepEqual(captures(tree), [
    ["!", "punctuation.special"],
    ["[", "punctuation.bracket"],
    ["a", "markup.link.label"],
    ["]", "punctuation.bracket"],
    ["(", "punctuation.bracket"],
    ["u", "markup.link.url"],
    [")", "punctuation.bracket"],
    ["\\!", "string.escape"],
    ["[", "punctuation.bracket"],
    ["b", "markup.link.label"],
    ["]", "punctuation.bracket"],
    ["(", "punctuation.bracket"],
    ["v", "markup.link.url"],
    [")", "punctuation.bracket"],
    ["`", "punctuation.delimiter"],
    ["![d](w)", "markup.raw"],
    ["`", "punctuation.delimiter"],
  ]);
});

test("Both footnote labels and their markers are distinct from literal text", () => {
  const tree = createParser().parse("a[^n] [^x]\n\n[^N]: note");
  assert.deepEqual(captures(tree), [
    ["[", "punctuation.bracket"],
    ["^", "character.special"],
    ["n", "label"],
    ["]", "punctuation.bracket"],
    ["[", "punctuation.bracket"],
    ["^", "character.special"],
    ["N", "label"],
    ["]", "punctuation.bracket"],
    [":", "punctuation.delimiter"],
  ]);
});

test("An alert marker differs from the image marker in its body", () => {
  const tree = createParser().parse("> [!NOTE]\n> ![](u)");
  assert.deepEqual(captures(tree), [
    [">", "markup.quote"],
    ["[", "punctuation.bracket"],
    ["!", "punctuation.delimiter"],
    ["NOTE", "keyword"],
    ["]", "punctuation.bracket"],
    [">", "markup.quote"],
    ["!", "punctuation.special"],
    ["[", "punctuation.bracket"],
    ["]", "punctuation.bracket"],
    ["(", "punctuation.bracket"],
    ["u", "markup.link.url"],
    [")", "punctuation.bracket"],
  ]);
});

test("Math treats escaped dollars and embedded markup as literal content", () => {
  const tree = createParser().parse(
    "$x\\$y$ $`$q$`$\n\n$$\n*a* [^n]\n$$\n\n[^n]",
  );
  assert.deepEqual(captures(tree), [
    ["$", "punctuation.delimiter"],
    ["x\\$y", "markup.math"],
    ["$", "punctuation.delimiter"],
    ["$`", "punctuation.delimiter"],
    ["$q$", "markup.math"],
    ["`$", "punctuation.delimiter"],
    ["$$", "punctuation.delimiter"],
    ["*a* [^n]", "markup.math"],
    ["$$", "punctuation.delimiter"],
  ]);
});

test("Toggling a task changes the checkbox capture after an edit", () => {
  const parser = createParser();
  const tree = parser.parse("- [ ] ~~old~~");
  assert.deepEqual(captures(tree), [
    ["-", "markup.list"],
    ["[ ]", "markup.list.unchecked"],
    ["~~", "punctuation.delimiter"],
    ["old", "markup.strikethrough"],
    ["~~", "punctuation.delimiter"],
  ]);
  tree.edit({
    startIndex: 3,
    oldEndIndex: 4,
    newEndIndex: 4,
    startPosition: { row: 0, column: 3 },
    oldEndPosition: { row: 0, column: 4 },
    newEndPosition: { row: 0, column: 4 },
  });
  assert.deepEqual(captures(parser.parse("- [x] ~~old~~", tree))[1], [
    "[x]",
    "markup.list.checked",
  ]);
});

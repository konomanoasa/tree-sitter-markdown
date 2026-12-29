import assert from "node:assert/strict";
import { readFileSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import language from "@konomanoasa/tree-sitter-markdown";
import Parser from "tree-sitter";
import { createTreeSitter, root } from "../scripts/tree-sitter.js";
import { createParser } from "./support/parser.js";

test("The CLI accepts the Markdown highlight query and its capture names", () => {
  using runner = createTreeSitter();
  const sample = join(runner.directory, "sample.md");
  const captures = join(runner.directory, "captures.txt");
  const settings = JSON.parse(
    readFileSync(join(root, ".tsqueryrc.json"), "utf8"),
  );
  writeFileSync(
    captures,
    `${Object.keys(settings.valid_captures.highlights).join("\n")}\n`,
  );
  writeFileSync(sample, "# Heading\n");
  const result = runner.run([
    "highlight",
    "--check",
    "--scope",
    "text.html.markdown",
    "--config-path",
    runner.configPath,
    "--captures-path",
    captures,
    sample,
  ]);
  assert.ifError(result.error);
  assert.equal(result.status, 0, result.stderr);
  assert.doesNotMatch(result.stderr, /Non-standard highlight captures/);
});

const query = new Parser.Query(language, language.HIGHLIGHTS_QUERY);

function captures(tree) {
  const leaves = new Map();
  for (const { node, name } of query.captures(tree.rootNode)) {
    assert.equal(node.childCount, 0, node.type);
    assert.ok(!leaves.has(node.startIndex), node.text);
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

test("Inline tags have their own delimiters next to autolinks and literal code", () => {
  const tree = createParser().parse(
    'x <i class="a&amp;b">x</i><br/> <ab:c> `<u>`',
  );
  assert.deepEqual(captures(tree), [
    ["<", "tag.delimiter"],
    ["i", "tag"],
    ["class", "tag.attribute"],
    ["=", "operator"],
    ['"', "punctuation.delimiter"],
    ["a", "string"],
    ["&", "character.special"],
    ["amp", "character.special"],
    [";", "character.special"],
    ["b", "string"],
    ['"', "punctuation.delimiter"],
    [">", "tag.delimiter"],
    ["<", "tag.delimiter"],
    ["/", "tag.delimiter"],
    ["i", "tag"],
    [">", "tag.delimiter"],
    ["<", "tag.delimiter"],
    ["br", "tag"],
    ["/", "tag.delimiter"],
    [">", "tag.delimiter"],
    ["<", "punctuation.bracket"],
    ["ab:c", "markup.link.url"],
    [">", "punctuation.bracket"],
    ["`", "punctuation.delimiter"],
    ["<u>", "markup.raw"],
    ["`", "punctuation.delimiter"],
  ]);
});

test("Block HTML distinguishes unquoted values, comments, declarations and literal bodies", () => {
  const tree = createParser().parse(
    "<div x=y/>a<!--b--><?pi c?><!D d><![CDATA[e]]>",
  );
  assert.deepEqual(captures(tree), [
    ["<", "tag.delimiter"],
    ["div", "tag"],
    ["x", "tag.attribute"],
    ["=", "operator"],
    ["y/", "string"],
    [">", "tag.delimiter"],
    ["a", "markup.raw"],
    ["<!--", "comment"],
    ["b", "comment"],
    ["-->", "comment"],
    ["<", "punctuation.delimiter"],
    ["?", "punctuation.delimiter"],
    ["pi", "keyword"],
    ["c", "markup.raw"],
    ["?", "punctuation.delimiter"],
    [">", "punctuation.delimiter"],
    ["<", "punctuation.delimiter"],
    ["!", "punctuation.delimiter"],
    ["D", "keyword"],
    ["d", "markup.raw"],
    [">", "punctuation.delimiter"],
    ["<", "punctuation.delimiter"],
    ["!", "punctuation.delimiter"],
    ["[", "punctuation.delimiter"],
    ["CDATA", "keyword"],
    ["[", "punctuation.delimiter"],
    ["e", "markup.raw"],
    ["]", "punctuation.delimiter"],
    ["]", "punctuation.delimiter"],
    [">", "punctuation.delimiter"],
  ]);
});

test("DOCTYPE keywords, name and quoted identifier exclude separator whitespace", () => {
  const tree = createParser().parse(
    '<!DOCTYPE html SYSTEM "about:legacy-compat">',
  );
  assert.deepEqual(captures(tree), [
    ["<", "punctuation.delimiter"],
    ["!", "punctuation.delimiter"],
    ["DOCTYPE", "keyword"],
    ["html", "constant"],
    ["SYSTEM", "keyword"],
    ['"', "punctuation.delimiter"],
    ["about:legacy-compat", "string"],
    ['"', "punctuation.delimiter"],
    [">", "punctuation.delimiter"],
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
  const tree = parser.parse("12) [ ] ~~old~~");
  assert.deepEqual(captures(tree), [
    ["12", "number"],
    [")", "markup.list"],
    ["[", "punctuation.bracket"],
    [" ", "markup.list.unchecked"],
    ["]", "punctuation.bracket"],
    ["~~", "punctuation.delimiter"],
    ["old", "markup.strikethrough"],
    ["~~", "punctuation.delimiter"],
  ]);
  tree.edit({
    startIndex: 5,
    oldEndIndex: 6,
    newEndIndex: 6,
    startPosition: { row: 0, column: 5 },
    oldEndPosition: { row: 0, column: 6 },
    newEndPosition: { row: 0, column: 6 },
  });
  assert.deepEqual(
    captures(parser.parse("12) [x] ~~old~~", tree)).slice(2, 5),
    [
      ["[", "punctuation.bracket"],
      ["x", "markup.list.checked"],
      ["]", "punctuation.bracket"],
    ],
  );
});

test("Every part of a valid character reference has the same capture", () => {
  const tree = createParser().parse(
    "1. [X] &amp; &#65; &#X04a; &unknown; &#x;",
  );
  assert.deepEqual(captures(tree), [
    ["1", "number"],
    [".", "markup.list"],
    ["[", "punctuation.bracket"],
    ["X", "markup.list.checked"],
    ["]", "punctuation.bracket"],
    ["&", "character.special"],
    ["amp", "character.special"],
    [";", "character.special"],
    ["&#", "character.special"],
    ["65", "character.special"],
    [";", "character.special"],
    ["&#X", "character.special"],
    ["04a", "character.special"],
    [";", "character.special"],
  ]);
});

test("References and escapes have separate captures in link targets and fence info", () => {
  const tree = createParser().parse(
    '[x](u&amp;v "t&#65;")\n~~~c\\+&#x41;\n&amp;\n~~~',
  );
  assert.deepEqual(captures(tree), [
    ["[", "punctuation.bracket"],
    ["x", "markup.link.label"],
    ["]", "punctuation.bracket"],
    ["(", "punctuation.bracket"],
    ["u", "markup.link.url"],
    ["&", "character.special"],
    ["amp", "character.special"],
    [";", "character.special"],
    ["v", "markup.link.url"],
    ['"', "punctuation.delimiter"],
    ["t", "string"],
    ["&#", "character.special"],
    ["65", "character.special"],
    [";", "character.special"],
    ['"', "punctuation.delimiter"],
    [")", "punctuation.bracket"],
    ["~~~", "punctuation.delimiter"],
    ["c", "label"],
    ["\\+", "string.escape"],
    ["&#x", "character.special"],
    ["41", "character.special"],
    [";", "character.special"],
    ["&amp;", "markup.raw.block"],
    ["~~~", "punctuation.delimiter"],
  ]);
});

test("Only table alignment colons receive special punctuation", () => {
  const tree = createParser().parse("a|b\n:---:|--:\n\n[a]: /u");
  assert.deepEqual(captures(tree), [
    ["|", "punctuation.delimiter"],
    [":", "punctuation.special"],
    ["---", "punctuation.delimiter"],
    [":", "punctuation.special"],
    ["|", "punctuation.delimiter"],
    ["--", "punctuation.delimiter"],
    [":", "punctuation.special"],
    ["[", "punctuation.bracket"],
    ["a", "markup.link.label"],
    ["]", "punctuation.bracket"],
    [":", "punctuation.delimiter"],
    ["/u", "markup.link.url"],
  ]);
});

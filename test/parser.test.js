import assert from "node:assert/strict";
import { test } from "node:test";
import { createParser } from "./support/parser.js";

const emphasisCount = 512;
const strongDepth = 200;
const lineCount = 512;
const entityCount = 1024;
const quoteDepth = 200;
const listDepth = 150;
const longFence = "~".repeat(256);
const maxLabelLength = 999;
const longestWord = "a".repeat(maxLabelLength - 2);
const referenceCount = 8500;
const spanningCount = 600;

const codeSpan = (width) => `${"`".repeat(width)}a${"`".repeat(width)}`;
const reference = (label) => `[${label}]\n\n[${label}]: /u`;

for (const { name, source, type, count } of [
  {
    name: "Repeated emphasis spans stay separate in one paragraph",
    source: "*a* ".repeat(emphasisCount),
    type: "emphasis",
    count: emphasisCount,
  },
  {
    name: "Strong emphasis nested 200 deep around one word keeps every delimiter",
    source: `${"**".repeat(strongDepth)}x${"**".repeat(strongDepth)}`,
    type: "strong_emphasis",
    count: strongDepth,
  },
  {
    name: "Only internal newlines become soft line breaks",
    source: "a\n".repeat(lineCount),
    type: "soft_line_break",
    count: lineCount - 1,
  },
  {
    name: "Consecutive entities inside a quote stay separate",
    source: `> ${"&amp;".repeat(entityCount)}`,
    type: "character_reference",
    count: entityCount,
  },
  {
    name: "Nested quotes retain one marker per level",
    source: `${"> ".repeat(quoteDepth)}a`,
    type: "block_quote_marker",
    count: quoteDepth,
  },
  {
    name: "Every nested marker on a long line starts its own item",
    source: `${"- ".repeat(listDepth)}a`,
    type: "list_item",
    count: listDepth,
  },
  {
    name: "Long backtick runs pair only with runs of the same width",
    source: `x ${codeSpan(80)} ${codeSpan(81)} ${codeSpan(512)}`,
    type: "code_span",
    count: 3,
  },
  {
    name: "Long tilde runs never split into shorter delimiters",
    source: `a${"~".repeat(101)}b~ a${"~".repeat(102)}b~~`,
    type: "strikethrough",
    count: 0,
  },
  {
    name: "A long fence ignores shorter runs until a matching fence",
    source: `${longFence}\n${"~".repeat(255)}\nbody\n${longFence}~\nnext`,
    type: "code_text",
    count: 2,
  },
  {
    name: "A label of 999 non-ASCII code points matches before case folding",
    source: reference("ß".repeat(maxLabelLength)),
    type: "link",
    count: 1,
  },
  {
    name: "A label of 1000 ASCII characters forms no definition",
    source: reference("a".repeat(maxLabelLength + 1)),
    type: "link_reference_definition",
    count: 0,
  },
  {
    name: "A supplementary character counts as one code point",
    source: reference(`${longestWord}🐾é`),
    type: "link",
    count: 1,
  },
  {
    name: "A carriage return and a line feed add two characters to a label",
    source: reference(`${longestWord}\r\nb`),
    type: "link",
    count: 0,
  },
  {
    name: "The indentation of a lazy line is outside the label length",
    source: `> [${longestWord}\n b]\n\n[${longestWord} b]: /u`,
    type: "link",
    count: 1,
  },
  {
    name: "Vertical tabs and form feeds collapse to a space in labels",
    source: "[a\v\fb]\n\n[\fa b\v]: /u",
    type: "link",
    count: 1,
  },
  {
    name: "ASCII controls invalidate bare destinations in links and definitions",
    source: "[a](u\u0001)\n\n[b]: /u\u007f\n\n[b]",
    type: "link",
    count: 0,
  },
  {
    name: "A bare destination can nest 32 but not 33 parentheses",
    source: [32, 33]
      .map((n) => `[a](${"(".repeat(n)}b${")".repeat(n)})`)
      .join(" "),
    type: "link",
    count: 1,
  },
  {
    name: "A final definition resolves every preceding reference",
    source: `${"[a]\n\n".repeat(referenceCount)}[a]: /u`,
    type: "link",
    count: referenceCount,
  },
  {
    name: "Emphasis spans more links than one scan can queue",
    source: `*${"[a](u) ".repeat(spanningCount)}b*`,
    type: "emphasis",
    count: 1,
  },
  {
    name: "Repeated math expressions stay intact across scanner queues",
    source: "$x*y*$ ".repeat(spanningCount),
    type: "inline_math",
    count: spanningCount,
  },
  {
    name: "Adjacent footnotes resolve across scanner queues",
    source: `${"[^a]".repeat(spanningCount)}\n\n[^a]: b`,
    type: "footnote_reference",
    count: spanningCount,
  },
  {
    name: "A link holds more image markers than one scan can queue",
    source: `[${"![a](u) ".repeat(spanningCount)}](v)`,
    type: "!",
    count: spanningCount,
  },
  {
    name: "An unmatched run does not hide code spans beyond one scanner queue",
    source: `\`x ${"``a`` ".repeat(spanningCount)}`,
    type: "code_span",
    count: spanningCount,
  },
  {
    name: "A quoted paragraph holds more bare line breaks than one scan can queue",
    source: `> ${"\\\n> ".repeat(spanningCount)}a`,
    type: "hard_line_break",
    count: spanningCount,
  },
  {
    name: "A quoted title spans more lines than one scan can queue",
    source: `> [a](u '${"b\n> ".repeat(spanningCount)}')`,
    type: "link",
    count: 1,
  },
  {
    name: "A long quoted definition keeps its title across scanner cuts",
    source: `> [a]: <b> '${"c\n> ".repeat(spanningCount)}d'`,
    type: "link_title",
    count: spanningCount + 1,
  },
  {
    name: "A quoted tag spans more lines than one scan can queue",
    source: `> <a b='${"c\n> ".repeat(spanningCount)}'>`,
    type: "inline_html",
    count: spanningCount + 1,
  },
  {
    name: "A row holds more cells than one scan can queue",
    source: `|${"*a* |".repeat(spanningCount)}\n|${"-|".repeat(spanningCount)}`,
    type: "emphasis",
    count: spanningCount,
  },
  {
    name: "A quoted table holds more cells than one scan can queue",
    source: `> |${"a|".repeat(spanningCount)}\n> |${"-|".repeat(spanningCount)}`,
    type: "|",
    count: 2 * (spanningCount + 1),
  },
]) {
  test(name, () => {
    const root = createParser().parse(source).rootNode;
    assert.equal(root.hasError, false);
    assert.equal(root.endIndex, source.length);
    assert.equal(root.descendantsOfType(type).length, count);
  });
}

test("A quoted label of any length in lines belongs to its definition", () => {
  const parser = createParser();
  for (let count = 0; count * 2 + 1 <= maxLabelLength; count++) {
    const source = `> [${"a\n> ".repeat(count)}b]: /u`;
    const root = parser.parse(source).rootNode;
    assert.equal(root.hasError, false, `${count} line breaks`);
    assert.equal(
      root.descendantsOfType("link_reference_definition").length,
      1,
      `${count} line breaks`,
    );
  }
});

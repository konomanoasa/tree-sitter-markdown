import assert from "node:assert/strict";
import { test } from "node:test";
import { createParser } from "./support/parser.js";

const emphasisCount = 512;
const inlineDepth = 450;
const lineCount = 512;
const entityCount = 1024;
const quoteDepth = 200;
const listDepth = 150;
const longTildeCount = 101;
const longFence = "~".repeat(256);
const maxLabelLength = 999;
const longestWord = "a".repeat(maxLabelLength - 2);
const noteReferences = Math.floor((maxLabelLength - 1) / "&lt;".length);
const longestNote = "&lt;".repeat(noteReferences);
const referenceCount = 8500;
const sectionCount = 300;
const sectionLines = 20;
const spanningCount = 600;
const deepestQuotes = 850;

const longTag = `<a ${"b='&amp;c' ".repeat(40)}>`;
const codeSpan = (width) => `${"`".repeat(width)}a${"`".repeat(width)}`;
const reference = (label) => `[${label}]\n\n[${label}]: /u`;
// Alternating match bytes prevent run-length compression.
const labels = (count) => "[a] [^a] [b] [c]\n\n".repeat(count);
const section = `${"[b] [^a]\n\n`[b] [^a]`\n\n".repeat(sectionLines)}[b]: /u\n\n`;
const strong = (depth) => `${"**".repeat(depth)}x${"**".repeat(depth)}`;
const nestedStrong = strong(inlineDepth);
const digits = [..."0123456789"];
const digitReferences = digits
  .map((digit) => `[${digit}] ${"[a] ".repeat(23)}`)
  .join("");

for (const { name, source, type, count } of [
  {
    name: "Repeated emphasis spans stay separate in one paragraph",
    source: "*a* ".repeat(emphasisCount),
    type: "emphasis",
    count: emphasisCount,
  },
  {
    name: "Strong emphasis nested 450 deep around one word keeps every delimiter",
    source: nestedStrong,
    type: "strong_emphasis",
    count: inlineDepth,
  },
  {
    name: "Strong emphasis nested 450 deep around a long tag keeps every delimiter",
    source: `${"**".repeat(inlineDepth)}${longTag}${"**".repeat(inlineDepth)}`,
    type: "strong_emphasis",
    count: inlineDepth,
  },
  {
    name: "Emphasis nested 450 deep goes on after a long tag",
    source: `${"*a ".repeat(inlineDepth)}${longTag}b${"*".repeat(inlineDepth)}`,
    type: "emphasis",
    count: inlineDepth,
  },
  {
    name: "A run of delimiters that a cell cuts leaves the next cell its own",
    source: `|a|b|\n|-|-|\n|${nestedStrong}|**b**c|`,
    type: "strong_emphasis",
    count: inlineDepth + 1,
  },
  {
    name: "Images nested 450 deep keep every bracket",
    source: `${"![".repeat(inlineDepth)}a${"](u)".repeat(inlineDepth)}`,
    type: "image",
    count: inlineDepth,
  },
  {
    name: "Only internal newlines become soft line breaks",
    source: "a\n".repeat(lineCount),
    type: "soft_line_break",
    count: lineCount - 1,
  },
  {
    name: "Consecutive named and numeric references stay separate across scanner queues",
    source: `> ${"&amp;&#65;&#x41;".repeat(entityCount)}`,
    type: "character_reference",
    count: entityCount * 3,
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
    source: `a${"~".repeat(longTildeCount)}b~ a${"~".repeat(longTildeCount + 1)}b~~`,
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
    name: "Fence info resumes between escapes and references without splitting the code",
    source: `~~~${"x\\+&#65;".repeat(spanningCount)}\n&#65;\n~~~`,
    type: "character_reference",
    count: spanningCount,
  },
  {
    name: "References in a bare destination and title survive scanner queue cuts",
    source: `[a](${"&amp;".repeat(spanningCount)} "${"&#x41;".repeat(spanningCount)}")`,
    type: "character_reference",
    count: 2 * spanningCount,
  },
  {
    name: "A footnote label longer than one scan can queue resumes in its definition",
    source: `[^${longestNote}]\n\n[^${longestNote}]: &lt;`,
    type: "character_reference",
    count: 2 * noteReferences + 1,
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
    name: "Definition separators cannot split a bare destination or cross two line endings",
    source: "[a]: /u\v/x\n\n[b]:\n\f\n/v",
    type: "link_reference_definition",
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
    name: "A final definition resolves its references among more labels than the state holds",
    source: `${labels(2000)}[a]: /u`,
    type: "link",
    count: 2000,
  },
  {
    name: "A final footnote resolves its references among more labels than the state holds",
    source: `${labels(2000)}[^a]: b`,
    type: "footnote_reference",
    count: 2000,
  },
  {
    name: "A definition in each section and a first one resolve references among more labels than the state holds",
    source: `[a]: /u\n\n${section.repeat(sectionCount)}[a]`,
    type: "link",
    count: sectionLines * sectionCount + 1,
  },
  {
    name: "A quoted paragraph holds more labels across lines than the state",
    source: `> x${" [a\n> b] [c] [d]".repeat(3000)}\n\n> [a b]: /u`,
    type: "link",
    count: 3000,
  },
  {
    name: "Emphasis goes on past the last label of a paragraph that holds more than the state",
    source: `*x ${"[a] [^a] [b] [c] ".repeat(2000)}[b* c] d*\n\n[a]: /u\n[b* c]: /u`,
    type: "emphasis",
    count: 1,
  },
  {
    name: "Lines like definitions stay text in a deep paragraph with more labels than the state holds",
    source: `${">".repeat(deepestQuotes)} x\n${"[a]: /u\n[b]: /v\n[c]: /w\n".repeat(3000)}\n> [a]: /u`,
    type: "link",
    count: 3000,
  },
  {
    name: "Rows hold more labels with escaped pipes than the state",
    source: `|a|\n|-|\n${`|${"[a\\|b] [c] [d] ".repeat(500)}|\n`.repeat(6)}\n[a|b]: /u`,
    type: "link",
    count: 3000,
  },
  {
    name: "A first definition resolves references between more brackets of code than the state holds",
    source: `[b]: /u\n\n${`[b]\n\n~~~\n${"a[b] = c[d] + e[f]\n".repeat(sectionLines)}~~~\n\n`.repeat(sectionCount)}`,
    type: "link",
    count: sectionCount,
  },
  {
    name: "A first definition resolves a reference after more brackets of raw HTML than the state holds",
    source: `[a]: /u\n\n<pre>\n[b]\n${labels(2000)}</pre>\n\n[a]`,
    type: "link",
    count: 1,
  },
  {
    name: "A first definition resolves as many references as the state holds",
    source: `[a]: /u\n\n${labels(1400)}`,
    type: "link",
    count: 1400,
  },
  {
    name: "Quotes nested 850 deep fit after more labels than the state holds",
    source: `${labels(2000)}${">".repeat(deepestQuotes)} a\n\n[a]: /u`,
    type: "block_quote",
    count: deepestQuotes,
  },
  {
    name: "Quotes nested 850 deep fit after many references to a first definition",
    source: `[a]: /u\n\n${labels(1000)}${">".repeat(deepestQuotes)} a`,
    type: "block_quote",
    count: deepestQuotes,
  },
  {
    name: "A definition in quotes nested 880 deep resolves references after them",
    source: `${">".repeat(880)} [a]: /u\n\n${labels(20)}`,
    type: "link",
    count: 20,
  },
  {
    name: "Quotes nested 850 deep fit before a first definition with many references",
    source: `${">".repeat(deepestQuotes)} [a]\n\n[a]: /u\n\n${labels(1000)}`,
    type: "block_quote",
    count: deepestQuotes,
  },
  {
    name: "Strong emphasis nested 450 deep fits before a first definition with many references",
    source: `[a] ${nestedStrong}\n\n[a]: /u\n\n${labels(1000)}`,
    type: "strong_emphasis",
    count: inlineDepth,
  },
  {
    name: "Strong emphasis nested 450 deep fits before ten definitions with many references each",
    source: `[a]\n\n${nestedStrong}\n\n${digits.map((digit) => `[${digit}]: /u\n`).join("")}\n${digitReferences.repeat(25)}`,
    type: "strong_emphasis",
    count: inlineDepth,
  },
  {
    name: "Strong emphasis nested 450 deep fits after code spans with many labels of a first definition",
    source: `[a]: /u\n\n${strong(250)}\n\n${"`[a] [^a] [b] [c]`\n\n".repeat(500)}${nestedStrong}\n\n${"[b] [^b] [c] [c]\n\n".repeat(800)}[b]: /u`,
    type: "strong_emphasis",
    count: 250 + inlineDepth,
  },
  {
    name: "Strong emphasis nested 450 deep fits twice between many references",
    source: `${labels(700)}${nestedStrong}\n\n${labels(30)}${nestedStrong}\n\n${labels(700)}[a]: /u`,
    type: "strong_emphasis",
    count: 2 * inlineDepth,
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
    name: "Repeated unclosed math openers do not hide math on the next line",
    source: `${"$`a` ".repeat(spanningCount)}\n$\`a\`b\`$`,
    type: "inline_math",
    count: 1,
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
    name: "Code spans survive more distinct widths than a scanner queue can save",
    source: `\`x ${Array.from({ length: spanningCount }, (_, i) => codeSpan(i + 2)).join(" ")}`,
    type: "code_span",
    count: spanningCount,
  },
  {
    name: "An unmatched run in a long table cell does not affect the next cell",
    source: `a\` ${"\\*".repeat(spanningCount)}\`\` | \`b\`\n-|-`,
    type: "code_span",
    count: 1,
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
    type: "attribute_text",
    count: spanningCount,
  },
  {
    name: "A nested quoted script tag holds more blank lines than one scan can queue",
    source: `> > <script${"\n> > ".repeat(spanningCount)}>`,
    type: "block_quote_marker",
    count: 2 * (spanningCount + 1),
  },
  {
    name: "A DOCTYPE identifier resumes across quote markers and scanner queues",
    source: `> <!DOCTYPE html PUBLIC '${"p\n> ".repeat(spanningCount)}' "s">`,
    type: "doctype_identifier_text",
    count: spanningCount + 1,
  },
  {
    name: "A single inline tag keeps attribute references across scanner queues",
    source: `a <i ${'title="x&amp;y" '.repeat(spanningCount)}/>`,
    type: "character_reference",
    count: spanningCount,
  },
  {
    name: "Block HTML keeps adjacent delimiters across scanner queues",
    source: `<div>${"<!D x><?p?><![CDATA[x]]><i/>".repeat(spanningCount)}</div>`,
    type: "cdata_section",
    count: spanningCount,
  },
  {
    name: "A long line of block HTML resumes inside unquoted values",
    source: `<div>${"<img src=a&#65;b>".repeat(spanningCount)}</div>`,
    type: "attribute_value",
    count: spanningCount,
  },
  {
    name: "A row holds more cells than one scan can queue",
    source: `|${"*a* |".repeat(spanningCount)}\n|${"-|".repeat(spanningCount)}`,
    type: "emphasis",
    count: spanningCount,
  },
  {
    name: "A quoted table keeps every pipe between aligned columns across scanner queues",
    source: `> |${"a|".repeat(spanningCount)}\n> |${":---:|".repeat(spanningCount)}`,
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

for (const { name, before, after } of [
  {
    name: "A nest deeper than the state holds leaves the next one whole",
    before: `[a]: /u\n\n[a]\n\n${"**a ".repeat(600)}${"a** ".repeat(600)}`,
    after: `${labels(40)}${"[a] [a] [b] [b] [b]\n\n".repeat(600)}[b]: /u`,
  },
  {
    name: "More matches with a first definition than the state holds leave the next nest whole",
    before: `[a]: /u\n\n${labels(2000)}`,
    after: "",
  },
]) {
  test(name, () => {
    const source = `${before}\n\n${nestedStrong}\n\n${after}`;
    const root = createParser().parse(source).rootNode;
    assert.equal(root.endIndex, source.length);
    const nest = root
      .descendantsOfType("strong_emphasis")
      .find((node) => node.text === nestedStrong);
    assert.equal(nest?.hasError, false);
    assert.equal(nest.descendantsOfType("strong_emphasis").length, inlineDepth);
  });
}

test("A reference that matches a first definition never becomes text without an error", () => {
  const source = `[a]: /u\n\n${labels(4000)}`;
  const root = createParser().parse(source).rootNode;
  assert.equal(root.endIndex, source.length);
  for (const paragraph of root.descendantsOfType("paragraph")) {
    if (paragraph.hasError) continue;
    assert.equal(
      paragraph.descendantsOfType("link").length,
      1,
      `the paragraph at ${paragraph.startIndex}`,
    );
  }
});

test("A quoted task keeps its leading markers across scanner queues", () => {
  const prefix = ">   \f\n".repeat(spanningCount);
  const source = `> - \v\n${prefix}>   [\n>   ] [a]\n\n[a]: /u`;
  const root = createParser().parse(source).rootNode;
  assert.equal(root.hasError, false);
  const [item] = root.descendantsOfType("task_list_item");
  assert.ok(item);
  const children = item.namedChildren;
  assert.equal(children.length, spanningCount + 5);
  assert.ok(
    children.slice(1, -3).every((n) => n.type === "block_quote_marker"),
  );
  assert.deepEqual(
    children.slice(-3).map((n) => [n.type, n.text]),
    [
      ["task_unchecked", "\n"],
      ["block_quote_marker", ">"],
      ["paragraph", "[a]"],
    ],
  );
  assert.equal(item.descendantsOfType("link").length, 1);
});

test("Quoted whitespace at paragraph edges keeps every marker with its owner across scanner queues", () => {
  const lines = 2 * spanningCount;
  const padding = "> \v\n".repeat(lines);
  const body = "> a\n> \f\n".repeat(spanningCount);
  const source = `${padding}${body}> b\n${padding}`;
  const root = createParser().parse(source).rootNode;
  assert.equal(root.hasError, false);
  assert.equal(
    root.descendantsOfType("block_quote_marker").length,
    2 * lines + 2 * spanningCount + 1,
  );
  const [quote] = root.namedChildren;
  assert.equal(
    quote.namedChildren.filter((node) => node.type === "block_quote_marker")
      .length,
    lines + 1,
  );
  assert.equal(
    quote.descendantsOfType("paragraph")[0].startIndex,
    padding.length + 2,
  );
  assert.equal(
    root.descendantsOfType("soft_line_break").length,
    2 * spanningCount,
  );
  assert.equal(
    root
      .descendantsOfType("text")
      .map((node) => node.text)
      .join(""),
    `${"a\f".repeat(spanningCount)}b`,
  );
});

const wideSpan = codeSpan(256);
const queueOffsets = 12;
const minEscapes = 300;
const maxEscapes = 700;
for (const { name, prefix, suffix, type, expected } of [
  {
    name: "A queue cut before an unmatched run preserves earlier code spans",
    prefix: "",
    suffix: "`a` ``b ```c",
    type: "code_span",
    expected: ["`a`"],
  },
  {
    name: "Odd and even backslash counts determine opening widths across queues",
    prefix: "`x ",
    suffix: ["\\```a``", "\\\\```b```", wideSpan].join(" "),
    type: "code_span",
    expected: ["``a``", "```b```", wideSpan],
  },
  {
    name: "Math before an unclosed opener stays math wherever a scanner queue ends",
    prefix: "",
    suffix: "$`x`$ $`y",
    type: "inline_math",
    expected: ["$`x`$"],
  },
]) {
  test(name, () => {
    const parser = createParser();
    for (let count = minEscapes; count <= maxEscapes; count++) {
      const source = `${prefix}${"\\*".repeat(count)}${suffix}`;
      const root = parser.parse(source).rootNode;
      assert.equal(root.hasError, false, `${count} escapes`);
      assert.deepEqual(
        root.descendantsOfType(type).map((node) => node.text),
        expected,
        `${count} escapes`,
      );
    }
  });
}

test("A queue cut inside a link destination keeps the rest of the destination", () => {
  const parser = createParser();
  for (let count = minEscapes; count <= maxEscapes; count++) {
    const destination = `/${"\\*".repeat(count)}`;
    for (const source of [
      `[a](${destination} "t")`,
      `[a](<${destination}>)`,
      `[a]: ${destination} "t"`,
      `[a]: <${destination}>`,
    ]) {
      const root = parser.parse(source).rootNode;
      assert.equal(root.hasError, false, `${count} escapes in ${source[3]}`);
      assert.deepEqual(
        root.descendantsOfType("link_destination").map((node) => node.text),
        [destination],
        `${count} escapes in ${source[3]}`,
      );
    }
  }
});

test("A tag cut by the queue in a cell stays markup when the first label is indexed", () => {
  const tag = `<i${" k=v".repeat(spanningCount)}>`;
  const root = createParser().parse(`a|b\n-|-\n${tag}[x]|c`).rootNode;
  assert.equal(root.hasError, false);
  assert.deepEqual(
    root.descendantsOfType("inline_html").map((node) => node.text),
    [tag],
  );
});

test("A link spanning scanner queues suppresses URLs only until its closing bracket", () => {
  const parser = createParser();
  const uri = "www.a.b~x~(";
  const body = ` ${"\\*".repeat(spanningCount)} ${uri}`;
  for (const { label, expected } of [
    { label: "[r]: /u", expected: [uri] },
    { label: "[s]: /u", expected: [`${uri}][r]`, uri] },
  ]) {
    const source = `[${body}][r] ${uri}\n\n${label}`;
    const root = parser.parse(source).rootNode;
    assert.equal(root.hasError, false, label);
    assert.deepEqual(
      root.descendantsOfType("uri").map((node) => node.text),
      expected,
      label,
    );
  }
});

test("A URL that takes a closing bracket leaves no bracket open after a queue cut", () => {
  const parser = createParser();
  for (let count = minEscapes; count <= maxEscapes; count++) {
    const source = `[x http://a.b] a@b.c ${"\\*".repeat(count)} *~http://c.d~]`;
    const root = parser.parse(source).rootNode;
    assert.deepEqual(
      root.descendantsOfType("uri").map((node) => node.text),
      ["http://a.b]", "http://c.d~]"],
      `${count} escapes`,
    );
  }
});

test("A URL in unresolved brackets keeps its text after the brackets across queue cuts", () => {
  const parser = createParser();
  for (let count = minEscapes; count <= maxEscapes; count++) {
    const uri = `http://a.b/${"&amp;".repeat(count)}]&amp;c`;
    const root = parser.parse(`[x ${uri}`).rootNode;
    assert.deepEqual(
      root.descendantsOfType("uri").map((node) => node.text),
      [uri],
      `${count} references`,
    );
  }
});

test("Emphasis closes right after an address wherever the queue is cut", () => {
  const parser = createParser();
  for (let count = minEscapes; count <= maxEscapes; count++) {
    for (const [type, address] of [
      ["uri", `http://a.b/${"&amp;".repeat(count)}c`],
      ["uri", `mailto:${"\\-".repeat(count)}a@b.c`],
      ["email_address", `${"\\-".repeat(count)}a@b.c`],
    ]) {
      const root = parser.parse(`**${address}** d`).rootNode;
      assert.equal(root.hasError, false, `${count} parts of a ${type}`);
      const [strong] = root.descendantsOfType("strong_emphasis");
      assert.deepEqual(
        strong.descendantsOfType(type).map((node) => node.text),
        [address],
        `${count} parts`,
      );
    }
  }
});

test("A run of delimiters pairs up as a whole wherever the queue is cut", () => {
  const parser = createParser();
  const run = (count) => "*".repeat(count);
  for (let count = 0; count < queueOffsets; count++) {
    for (const { before, source, depth } of [
      { before: "a", source: `${run(800)}b${run(800)}c`, depth: 400 },
      { before: "\\*", source: `${run(700)}(b)${run(700)} c`, depth: 350 },
      {
        before: `a ${run(100)}`,
        source: `${run(700)}(b)${run(700)} c`,
        depth: 350,
      },
    ]) {
      const label = `${count} escapes before ${before.slice(0, 4)}`;
      const start = "\\#".repeat(count) + before;
      const root = parser.parse(start + source).rootNode;
      assert.equal(root.hasError, false, label);
      const strong = root.descendantsOfType("strong_emphasis");
      assert.equal(strong.length, depth, label);
      assert.equal(strong[0].startIndex, start.length, label);
    }
  }
});

test("Addresses in a row stay whole wherever the queue is cut", () => {
  const parser = createParser();
  for (let count = 0; count < queueOffsets; count++) {
    for (const { source, address } of [
      { source: ")__a@b.c", address: "_a@b.c" },
      { source: " a\\_@b.c&amp;", address: "a\\_@b.c" },
      { source: "<a@b.c>", address: "a@b.c" },
    ]) {
      const { rootNode } = parser.parse(
        "\\#".repeat(count) + source.repeat(entityCount),
      );
      const label = `${count} escapes before ${source}`;
      assert.equal(rootNode.hasError, false, label);
      assert.deepEqual(
        rootNode.descendantsOfType("email_address").map((node) => node.text),
        Array(entityCount).fill(address),
        label,
      );
    }
  }
});

test("Every text of a cell keeps its escaped pipes apart across queue cuts", () => {
  const parser = createParser();
  for (let count = minEscapes; count <= maxEscapes; count++) {
    const pipes = "\\|".repeat(count);
    for (const { type, source, others } of [
      { type: "code_span", source: `\`${pipes}\``, others: 2 },
      { type: "inline_math", source: `$${pipes}$`, others: 2 },
      { type: "inline_math", source: `$\`${pipes}\`$`, others: 2 },
      { type: "uri", source: `<ab:${pipes}>`, others: 1 },
      { type: "attribute_value", source: `<a b=${pipes}>`, others: 0 },
      { type: "doctype", source: `<!DOCTYPE ${pipes}>`, others: 4 },
      { type: "footnote_reference", source: `[^${pipes}]`, others: 3 },
    ]) {
      const note = `[^${"|".repeat(count)}]: n`;
      const root = parser.parse(`x ${source}|b\n-|-\n\n${note}`).rootNode;
      assert.equal(root.hasError, false, `${count} pipes in a ${type}`);
      const [node] = root.descendantsOfType(type);
      assert.equal(
        node.childCount,
        count + others,
        `${count} pipes in a ${type}`,
      );
    }
  }
});

test("A URL inside open brackets ends with the backslash of a final escape wherever the queue is cut", () => {
  const parser = createParser();
  for (let count = minEscapes; count <= maxEscapes; count++) {
    for (const escaped of ["<", ")", "?", "~"]) {
      const source = `[${"\\*".repeat(count)} www.a.b\\${escaped} x`;
      const root = parser.parse(source).rootNode;
      assert.deepEqual(
        root.descendantsOfType("uri").map((node) => node.text),
        ["www.a.b\\"],
        `${count} escapes before \\${escaped}`,
      );
    }
  }
});

test("An address after a reference to a space starts there however long the paragraph", () => {
  const parser = createParser();
  for (let count = minEscapes; count <= maxEscapes; count++) {
    const root = parser.parse(`${"@".repeat(count)}&#32;a@b.c`).rootNode;
    assert.deepEqual(
      root.descendantsOfType("email_address").map((node) => node.text),
      ["a@b.c"],
      `${count} at signs`,
    );
  }
});

test("Hard line breaks and addresses stay whole however many delimiters and at signs precede them", () => {
  const parser = createParser();
  for (let count = minEscapes; count <= maxEscapes; count++) {
    for (const { source, types } of [
      {
        source: `${"a* ".repeat(count)}@  \nb`,
        types: ["text", "hard_line_break", "text"],
      },
      {
        source: `${"@ ".repeat(count)}a@b.c @`,
        types: ["text", "extended_autolink", "text"],
      },
    ]) {
      const [paragraph] = parser.parse(source).rootNode.children;
      assert.deepEqual(
        paragraph.children.map((node) => node.type),
        types,
        `${count} times ${source.slice(0, 2)}`,
      );
    }
  }
});

test("The space before a closing delimiter on a quoted line is part of no value wherever the queue is cut", () => {
  const parser = createParser();
  for (let count = minEscapes; count * 2 <= maxLabelLength; count++) {
    const lines = "a\n> ".repeat(count);
    for (const { type, source } of [
      { type: "link_label", source: `> [${lines}]: /u` },
      { type: "link_title", source: `> [b]: /u\n> '${lines}'` },
      { type: "link_title", source: `> [b](/u\n> '${lines}')` },
    ]) {
      const root = parser.parse(source).rootNode;
      assert.equal(root.hasError, false, `${count} lines in a ${type}`);
      assert.deepEqual(
        root.descendantsOfType(type).map((node) => node.text),
        [...Array(count).fill("a\n")],
        `${count} lines in a ${type}`,
      );
    }
  }
});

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

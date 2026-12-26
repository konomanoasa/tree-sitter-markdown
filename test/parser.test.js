import assert from "node:assert/strict";
import { test } from "node:test";
import { createParser } from "./support/parser.js";

const emphasisCount = 512;
const strongDepth = 200;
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

test("A checkbox can follow leading whitespace only within the first paragraph", () => {
  const parser = createParser();
  for (const { source, type, paragraphs } of [
    { source: "- \v[ ] a", type: "task_list_item", paragraphs: ["a"] },
    { source: "- \v\n  [ ] a", type: "task_list_item", paragraphs: ["a"] },
    { source: "- \f\n  [x] a", type: "task_list_item", paragraphs: ["a"] },
    { source: "- [ ] ", type: "task_list_item", paragraphs: [] },
    { source: "- [ ] \v", type: "task_list_item", paragraphs: ["\v"] },
    { source: "- [x]\n  \f ", type: "task_list_item", paragraphs: ["\f"] },
    {
      source: "- \v\r\n  \f\r\n  [x] a\r\n  ===",
      type: "task_list_item",
      paragraphs: ["a\r\n  ==="],
    },
    {
      source: "- \v\n\n  [ ] a",
      type: "list_item",
      paragraphs: ["\v", "[ ] a"],
    },
    {
      source: "- a\n  \f\n  [x] b",
      type: "list_item",
      paragraphs: ["a\n  \f\n  [x] b"],
    },
  ]) {
    const root = parser.parse(source).rootNode;
    assert.equal(root.hasError, false, source);
    const [list] = root.namedChildren;
    assert.equal(list.firstNamedChild?.type, type, source);
    assert.deepEqual(
      list.descendantsOfType("paragraph").map((node) => node.text),
      paragraphs,
      source,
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

test("A checkbox accepts one line ending character regardless of continuation indentation", () => {
  const parser = createParser();
  for (const { source, expected } of [
    { source: "- [\n] a", expected: ["\n"] },
    { source: "- [\n  ] a", expected: ["\n"] },
    { source: "- - [\r\t] a", expected: ["\r"] },
    { source: "> - [\r ] a", expected: ["\r"] },
    { source: "- [\r\n] a", expected: [] },
    { source: "> - [\r\n>   ] a", expected: [] },
    { source: "- [\n\n  ] a", expected: [] },
    { source: "- [\n  \v] a", expected: [] },
    { source: "- [\n  ]a", expected: [] },
  ]) {
    const root = parser.parse(source).rootNode;
    assert.equal(root.hasError, false, source);
    assert.deepEqual(
      root.descendantsOfType("task_unchecked").map((node) => node.text),
      expected,
      source,
    );
  }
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

test("Literal brackets leave the URL and following inline syntax unchanged", () => {
  const parser = createParser();
  for (const uri of [
    "www.a.b~x~(",
    "http://b.c[d](u)",
    "https://a.b/`x`z",
    "www.a.b/*x*/",
  ]) {
    for (const prefix of ["x (", "[ (", "[a ", "[ [a "]) {
      const source = `${prefix}${uri} [b](v)`;
      const root = parser.parse(source).rootNode;
      assert.equal(root.hasError, false, source);
      assert.deepEqual(
        root.firstNamedChild?.namedChildren.map((node) => [
          node.type,
          node.text,
        ]),
        [
          ["text", prefix],
          ["extended_autolink", uri],
          ["text", " "],
          ["link", "[b](v)"],
        ],
        source,
      );
    }
  }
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

test("An address elsewhere in the paragraph does not change how a URL start is judged", () => {
  const parser = createParser();
  const uris = (source) =>
    parser
      .parse(source)
      .rootNode.descendantsOfType("uri")
      .map((node) => node.text);
  for (const source of [
    "x&#32;http://a.b",
    "[x&#32;http://a.b]",
    "~x www.a.b.~!A",
  ]) {
    assert.deepEqual(uris(`a@b.c ${source}`), uris(source), source);
    assert.deepEqual(
      uris(`[x http://c.d] ${source}`),
      ["http://c.d]", ...uris(source)],
      source,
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

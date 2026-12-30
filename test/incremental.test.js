import assert from "node:assert/strict";
import { test } from "node:test";
import { snapshot } from "./support/cst.js";
import { createParser } from "./support/parser.js";

function point(source, index) {
  const lines = source.slice(0, index).split("\n");
  return { row: lines.length - 1, column: lines.at(-1).length };
}

function applyEdit(parser, tree, source, startIndex, remove, insert) {
  const oldEndIndex = startIndex + remove.length;
  const newEndIndex = startIndex + insert.length;
  assert.equal(source.slice(startIndex, oldEndIndex), remove);
  const next = source.slice(0, startIndex) + insert + source.slice(oldEndIndex);
  tree.edit({
    startIndex,
    oldEndIndex,
    newEndIndex,
    startPosition: point(source, startIndex),
    oldEndPosition: point(source, oldEndIndex),
    newEndPosition: point(next, newEndIndex),
  });
  const edited = parser.parse(next, tree);
  const fresh = createParser().parse(next);
  assert.equal(edited.rootNode.hasError, false, next);
  assert.equal(fresh.rootNode.hasError, false, next);
  assert.deepEqual(snapshot(edited.rootNode), snapshot(fresh.rootNode), next);
  return { source: next, tree: edited };
}

function checkEdit(before, startIndex, remove, insert) {
  const parser = createParser();
  const initial = parser.parse(before);
  assert.equal(initial.rootNode.hasError, false);
  const { source, tree } = applyEdit(
    parser,
    initial,
    before,
    startIndex,
    remove,
    insert,
  );
  applyEdit(parser, tree, source, startIndex, insert, remove);
}

const manyLabels = "[a] [^a] [b] [c]\n\n".repeat(1600);

for (const [name, source, startIndex, remove, insert] of [
  ["Split a paragraph between multibyte characters", "あい", 1, "", "\n\n"],
  ["Add content to a whitespace-only paragraph", "\v\f\n# b", 1, "", "a"],
  ["Make a Setext content line whitespace only", "a\n\fb\n===", 3, "b", ""],
  ["Extend a quoted paragraph over a form feed", "> a\n> \f", 7, "", "b"],
  ["End a type 7 HTML block opener with text", "<a>\v\nb", 4, "", "x"],
  ["Invalidate a table delimiter with a form feed", "a|b\n-|-", 6, "", "\f"],
  ["Separate Setext underline into a thematic break", "a\n---", 2, "", "\n"],
  ["Make a quote continuation lazy", "> *a\n> b*", 5, "> ", ""],
  ["Start a list after a lazy quote", "> a\n2. b", 4, "2", "1"],
  ["Move a number out of a nested quote", "1. > a\n   2. b", 7, "   ", ""],
  ["Interrupt a list paragraph with an HTML block", "- a\n<i>", 5, "i", "div"],
  [
    "Turn an alert into an ordinary quote",
    "> [!TIP]\n> body",
    4,
    "TIP",
    "other",
  ],
  ["Complete an alert with a quoted body", "> [!NOTE]\na", 10, "", "> "],
  ["Nest the first line of an alert", "> [!TIP]\n> x", 0, "", "> "],
  ["Split emphasis across two block quotes", "> *a\n> b*", 5, "", "\n"],
  ["Add a definition after a shortcut reference", "[a]", 3, "", "\n\n[a]: /u"],
  [
    "Define a label after more labels than the state holds",
    `${manyLabels}[a]: /u`,
    manyLabels.length,
    "",
    "[b]: /v\n",
  ],
  [
    "Add a reference before more labels than the state holds",
    `${manyLabels}[a]: /u`,
    0,
    "",
    "[a] ",
  ],
  ["Indent a definition into a code block", "[a]\n\n[a]: /u", 5, "", "    "],
  [
    "Invalidate an earlier shortcut by indenting the second definition",
    "[b]\n\n[a]: /u\n   [b]: /v",
    13,
    "",
    " ",
  ],
  [
    "Move a trailing form feed from a definition to the line above a Setext underline",
    "[a]: /u\f\n===\n\n[a]",
    7,
    "",
    "\n",
  ],
  ["Omit the quote marker after a definition", "> [x]: /u\n>   b", 10, ">", ""],
  [
    "Omit the quote marker on a second definition",
    "> [a]: /u\n> [b]: /v\n\n[b]",
    10,
    ">",
    "",
  ],
  ["Rename a definition before its use", "[a]: /u\n\n[a]", 1, "a", "b"],
  ["Rename a definition after its use", "[a]\n\n[a]: /u", 6, "a", "b"],
  ["Resolve a footnote in an earlier paragraph", "a[^n]", 5, "", "\n\n[^n]: b"],
  ["Rename a footnote before its use", "[^n]: a\n\nb[^n]", 2, "n", "b"],
  ["Remove a footnote after its use", "[^a]\n\n[^a]: b", 6, "[^a]: b", ""],
  [
    "Replace a shortcut and footnote with text and an inline link",
    "[a][^m]\n\n[a]: /a\n[^m]: note",
    7,
    "",
    "(u)",
  ],
  ["Continue a footnote after a hard break", "[^x]: a\nb", 7, "", "  "],
  ["Close a fence before a heading", "~~~\nx\n# z", 6, "", "~~~\n"],
  ["Complete an inline tag", "a <i id='x'", 11, "", ">"],
  ["Close a multiline attribute before a tag", '<div a="x\n<b>', 9, "", '">'],
  ["Give an attribute a value on the next line", "> <div a\n> b>", 11, "", "="],
  ["Complete a tag across a quote marker", "> <script\n> ]", 12, "]", ">"],
  ["Remove the value after a line break", "> <div b= \n> x>", 13, "x", ""],
  ["Break the end tag opener", "a </i>", 3, "/", ""],
  ["Remove the slash from a self-closing inline tag", "a <i/>", 4, "/", ""],
  ["Break a declaration opener", "a <!D x>", 3, "!", ""],
  ["Turn a generic declaration into a DOCTYPE", "a <!D html>", 5, "", "OCTYPE"],
  [
    "Change the role of a quoted DOCTYPE identifier",
    '<!DOCTYPE html SYSTEM "id">',
    15,
    "SYSTEM",
    "PUBLIC",
  ],
  ["Separate an instruction close", "a <?p?>", 6, "", " "],
  ["Break the CDATA opener", "a <![CDATA[x]]>", 4, "[", ""],
  ["Remove the last CDATA bracket", "<![CDATA[x]]>", 11, "]", ""],
  ["Expose HTML after closing a comment", "<!--\n<i>\n-->\n", 5, "", "-->"],
  ["Move a multiline comment into a paragraph", "<!--a\nb-->", 0, "", "x "],
  ["Split attribute text at a reference", '<div b="a\nb">', 10, "", "&amp;"],
  ["End an HTML block inside a quoted value", '<div b="a\nb">', 10, "", "\n"],
  [
    "Make a script body ordinary block HTML",
    "<script>\n<i>\n</script>",
    1,
    "script",
    "div",
  ],
  ["Turn a paragraph into a two-column table", "a | b\n--- |", 11, "", " ---"],
  ["Center the first table column", "a|b\n:---|--", 8, "", ":"],
  ["Continue a table across a single pipe", "a|b\n-|-\n\nc|d", 8, "", "|"],
  ["Add an empty cell to a row with one pipe", "a\n:-\n|", 6, "", "|"],
  [
    "Add an extra column under a lazy list header",
    "- a\n |b|c\n  -|-",
    15,
    "",
    "|-",
  ],
  ["Turn a numbered task into ordinary text", "12) [x] a", 2, ")", ""],
  ["Nest the second list item", "- one\n- two", 6, "", "  "],
  ["End an item with a second blank line", "-\n  a\n\n  b", 6, "", "\n"],
  [
    "Move the first paragraph onto the marker line",
    "-\n  a\n\n\n  b",
    1,
    "\n  ",
    " ",
  ],
  [
    "Continue an item across a quoted blank line",
    "> - a \n>\n> b",
    11,
    "",
    "  ",
  ],
  ["End a list after a padded heading", "- # a # \t\n\n- b", 11, "- ", ""],
  ["Complete emphasis", "*abc", 4, "", "*"],
  ["Close an inline expression around emphasis", "$*x*", 4, "", "$"],
  ["Complete math after a lone backtick", "$`a`b$", 5, "", "`"],
  ["Escape the closing backtick of inline math", "$`a`$", 3, "", "\\"],
  ["Make math into a code span", "$`x`$", 0, "$", ""],
  ["Extend display math over a heading", "$$\n# x\n\na", 7, "", "$$\n"],
  ["Open display math inside a quote", "> $$\n> x\n> $", 12, "", "$"],
  ["Add a second space before display math", "a \n$$x$$", 2, "", " "],
  ["Escape a hard break before display math", "a\\\n$$x$$", 2, "", "\\"],
  [
    "Close display math after a quoted hard break",
    "> a\\\n> $$\n> x\n> $",
    17,
    "",
    "$",
  ],
  ["Turn display math into indented code", "$$x$$", 0, "", "    "],
  ["Close a span containing emphasis", "`*abc*", 6, "", "`"],
  ["Escape a table pipe", "a|b\n-|---\nx|y|z", 11, "", "\\"],
  ["Rename a full reference label", "[a *b*][k]\n\n[k]: /u", 13, "k", "q"],
  [
    "Change a quoted multiline definition",
    "> [one\n> two]: /url\n\n[one two]",
    9,
    "two",
    "new",
  ],
  ["Turn a link into an image", "[a](u)", 0, "", "!"],
  ["Separate an image marker from its bracket", "![a](u)", 1, "", " "],
  [
    "Resolve a shortcut image by adding its definition",
    "![a]",
    4,
    "",
    "\n\n[a]: /u",
  ],
  ["Uncheck a task", "- [x] one", 3, "x", " "],
  [
    "Replace a reference name with hexadecimal digits",
    "&amp;",
    1,
    "amp",
    "#x41",
  ],
  ["Change a decimal reference to hexadecimal", "&#65;", 2, "", "x"],
  ["Remove the semicolon of a numeric reference", "a &#65; b", 6, ";", ""],
  ["Escape a reference in a link destination", "[x](a&amp;b)", 5, "", "\\"],
  ["Complete a reference in a definition title", '[x]: u "&#65"', 12, "", ";"],
  ["Escape a reference in fence info", "~~~a&amp;b\nx\n~~~", 4, "", "\\"],
  [
    "Complete an email address with a character reference",
    "a&#64b.c",
    5,
    "",
    ";",
  ],
  ["Start a task on a quoted continuation", "> -\n>   x", 8, "", "[x] "],
  [
    "Separate a checkbox from the first paragraph",
    "- \v\n  [ ] a",
    4,
    "",
    "\n",
  ],
  ["Add text before a quoted checkbox", "> - \f\n>   [x] a", 5, "", "b"],
  ["Split a checkbox across quote lines", "> - [x] a", 5, "x", "\n>   "],
  ["Turn a checkbox LF into CRLF", "- [\n  ] a", 3, "", "\r"],
  ["Turn a task into a Setext heading", "- [ ] a", 7, "", "\n  ---"],
  [
    "Move the task body to another line",
    "- [x] [a]: /u\n\n[a]",
    5,
    " ",
    "\n  ",
  ],
  ["Join a definition to a table", "[a]: /u\n\nb|c\n-|-\n\n[a]", 8, "\n", ""],
  ["Close an outer link around a bare URL", "[ http://a.b ]", 14, "", "(u)"],
  ["Restore strike markers inside a link", "[ (www.a.b~x~( ]", 16, "", "(u)"],
  [
    "Resolve a reference around a URL containing a code span",
    "[ www.a.b`x`z][r]",
    17,
    "",
    "\n\n[r]: /u",
  ],
  ["Invalidate a nested link", "[a [b](c) [d] e](f)", 8, ")", ""],
  ["End an email domain with a second period", "a@b.c.d", 6, "", "."],
  [
    "Supply an XMPP resource before a final period",
    "xmpp:a@b.c/.",
    11,
    "",
    "d",
  ],
  ["Join the last two XMPP resource parts", "xmpp:a@b.c/d/e", 12, "/", "@"],
  ["Change domain letters to a symbol", "https://例え.テスト", 8, "例え", "😀"],
  [
    "Start a second code span after an unmatched run",
    "`a ``b`` ``c",
    12,
    "",
    "``",
  ],
  [
    "Extend a closing fence beyond 255 marks",
    `${"~".repeat(256)}\na\n${"~".repeat(255)}\nb`,
    259,
    "",
    "~",
  ],
]) {
  test(`${name} and undo the edit`, () =>
    checkEdit(source, startIndex, remove, insert));
}

test("Add a matching backtick run beyond a scanner queue and undo the edit", () => {
  const escapeCount = 600;
  const padding = "\\*".repeat(escapeCount);
  const source = `\`x ${padding}\`\`a ${padding}x`;
  checkEdit(source, source.length, "", "``");
});

test("A footnote definition changes only the paragraph without an inline target", () => {
  const parser = createParser();
  const initial = "[a][^m](u)\n\n[a][^m]\n\n[a]: /a";
  const definition = "\n[^m]: note";
  let source = initial;
  let tree = parser.parse(source);
  assert.equal(tree.rootNode.hasError, false);
  const first = snapshot(tree.rootNode.firstNamedChild);
  for (const [remove, insert, notes] of [
    ["", definition, 1],
    [definition, "", 0],
  ]) {
    ({ source, tree } = applyEdit(
      parser,
      tree,
      source,
      initial.length,
      remove,
      insert,
    ));
    assert.deepEqual(snapshot(tree.rootNode.firstNamedChild), first, source);
    assert.equal(
      tree.rootNode.descendantsOfType("footnote_reference").length,
      notes,
      source,
    );
  }
});

test("Editing an alert, math and a footnote updates both an image and a table", () => {
  const parser = createParser();
  const initial =
    "> [!TIP]\n> ![see [^n] $x$](u)\n\nA|B\n-|-\n[^n]|`[^n]`\n\n[^n]: $x^2$\n";
  let source = initial;
  let tree = parser.parse(source);
  assert.equal(tree.rootNode.hasError, false);
  for (const { before, after, alerts, notes, math } of [
    { before: "[^n]:", after: "[^other]:", alerts: 1, notes: 0, math: 2 },
    { before: "> [!TIP]", after: "[!TIP]", alerts: 0, notes: 0, math: 2 },
    { before: "$x$", after: "$x", alerts: 0, notes: 0, math: 1 },
    { before: "$x]", after: "$x$]", alerts: 0, notes: 0, math: 2 },
    { before: "[!TIP]", after: "> [!TIP]", alerts: 1, notes: 0, math: 2 },
    { before: "[^other]:", after: "[^n]:", alerts: 1, notes: 2, math: 2 },
  ]) {
    const startIndex = source.indexOf(before);
    assert.ok(startIndex >= 0);
    ({ source, tree } = applyEdit(
      parser,
      tree,
      source,
      startIndex,
      before,
      after,
    ));
    const root = tree.rootNode;
    assert.equal(root.descendantsOfType("alert").length, alerts);
    assert.equal(root.descendantsOfType("footnote_reference").length, notes);
    assert.equal(root.descendantsOfType("inline_math").length, math);
    assert.equal(root.descendantsOfType("image").length, 1);
    assert.equal(root.descendantsOfType("table").length, 1);
    assert.equal(root.descendantsOfType("code_text")[0].text, "[^n]");
  }
  assert.equal(source, initial);
});

test("Fence, table and terminal definition edits preserve the untouched heading", () => {
  const parser = createParser();
  let source = "# Title\n\nlead\n\n[x]\n\na|b\n-|-\n1|2\n\n[x]: /u\n";
  let tree = parser.parse(source);
  assert.equal(tree.rootNode.hasError, false);
  const headingLeaves = tree.rootNode.namedChildren[0].namedChildren.map(
    (n) => n.id,
  );
  assert.equal(headingLeaves.length, 2);
  for (const { before, after, links, tables } of [
    { before: "a|b", after: "~~~\na|b", links: 0, tables: 0 },
    { before: "1|2", after: "1|2\n~~~", links: 1, tables: 0 },
    { before: "~~~\na|b", after: "a|b", links: 0, tables: 1 },
    { before: "1|2\n~~~", after: "1|2", links: 1, tables: 1 },
    { before: "-|-", after: "-|", links: 1, tables: 0 },
    { before: "[x]:", after: "[z]:", links: 0, tables: 0 },
    { before: "-|", after: "-|-", links: 0, tables: 1 },
    { before: "[z]:", after: "[x]:", links: 1, tables: 1 },
  ]) {
    const startIndex = source.indexOf(before);
    assert.ok(startIndex >= 0);
    ({ source, tree } = applyEdit(
      parser,
      tree,
      source,
      startIndex,
      before,
      after,
    ));
    const root = tree.rootNode;
    assert.deepEqual(
      root.namedChildren[0].namedChildren.map((n) => n.id),
      headingLeaves,
      source,
    );
    assert.equal(root.descendantsOfType("link").length, links, source);
    assert.equal(root.descendantsOfType("table").length, tables, source);
  }
});

for (const { name, source, startIndex, remove, insert } of [
  {
    name: "Widening a delimiter row",
    source: "a\nb\n\n# c\n\n# d",
    startIndex: 2,
    remove: "b",
    insert: "-|-",
  },
  {
    name: "Lengthening a fence",
    source: "~~~\na\n~~~\n\n# b\n\n# c",
    startIndex: 0,
    remove: "~~~\na\n~~~",
    insert: "~~~~\na\n~~~~",
  },
  {
    name: "Quoting the text of an item",
    source: "- a\n\n# b\n\n# c",
    startIndex: 2,
    remove: "",
    insert: "> ",
  },
  {
    name: "Adding an item",
    source: "- aa\n- bb\n- cc\n- dd",
    startIndex: 4,
    remove: "",
    insert: "\n- a",
  },
]) {
  test(`${name} reuses the last text`, () => {
    const parser = createParser();
    const initial = parser.parse(source);
    const lastText = (tree) =>
      tree.rootNode.descendantsOfType("text").at(-1).id;
    const expected = lastText(initial);
    const { tree } = applyEdit(
      parser,
      initial,
      source,
      startIndex,
      remove,
      insert,
    );
    assert.equal(lastText(tree), expected);
  });
}

const laterCount = 20;

for (const { name, source, startIndex, type } of [
  {
    name: "in a heading",
    source: `# a\n${"# b\n".repeat(laterCount)}`,
    startIndex: 3,
    type: "atx_heading",
  },
  {
    name: "in the last line of a code block",
    source: `~~~\na\n~~~\n\n${"b\n\n".repeat(laterCount)}`,
    startIndex: 5,
    type: "paragraph",
  },
  {
    name: "in a code line between blank lines",
    source: `~~~\n\na\n\n${"b\n\n".repeat(laterCount)}~~~`,
    startIndex: 6,
    type: "code_text",
  },
  {
    name: "at the end of a table",
    source: `a|b\n-|-\nc|d\n\n${"e\n\n".repeat(laterCount)}`,
    startIndex: 11,
    type: "paragraph",
  },
  {
    name: "in a row",
    source: `a|b\n-|-\nc|d\n${"e|f\n".repeat(laterCount)}`,
    startIndex: 11,
    type: "table_row",
  },
  {
    name: "at the end of a quote",
    source: `> a\n\n${"b\n\n".repeat(laterCount)}`,
    startIndex: 3,
    type: "paragraph",
  },
  {
    name: "in a paragraph of a quote",
    source: `> a\n>\n> b\n${">\n> c\n".repeat(laterCount)}`,
    startIndex: 9,
    type: "paragraph",
  },
  {
    name: "at the end of a list",
    source: `- a\n- b\n\n${"c\n\n".repeat(laterCount)}`,
    startIndex: 7,
    type: "paragraph",
  },
  {
    name: "in the first item",
    source: `- a\n${"- b\n".repeat(laterCount)}`,
    startIndex: 3,
    type: "list_item",
  },
  {
    name: "in a nested item",
    source: `- a\n  - b\n${"- c\n  - d\n".repeat(laterCount / 2)}`,
    startIndex: 9,
    type: "list_item",
  },
  {
    name: "in a paragraph of an item",
    source: `- a\n\n  b\n\n${"  c\n\n".repeat(laterCount)}`,
    startIndex: 8,
    type: "paragraph",
  },
  {
    name: "in a task before any link",
    source: `- [ ] a\n${"- [ ] b\n".repeat(laterCount)}`,
    startIndex: 7,
    type: "task_list_item",
  },
]) {
  test(`Typing ${name} reuses the later nodes`, () => {
    const parser = createParser();
    const initial = parser.parse(source);
    // The adjacent node may be rebuilt.
    const laterNodes = (tree) =>
      tree.rootNode
        .descendantsOfType(type)
        .slice(1 - laterCount)
        .map((n) => n.id);
    const expected = laterNodes(initial);
    const { tree } = applyEdit(parser, initial, source, startIndex, "", "x");
    assert.deepEqual(laterNodes(tree), expected);
  });
}

for (const { name, initial, edits } of [
  {
    name: "Table rows",
    initial: "a|b\n-|-\nc|d\ne|f\n\ng",
    edits: [
      { startIndex: 9, remove: "", insert: "x" },
      { startIndex: 16, remove: "", insert: "|" },
      { startIndex: 13, remove: "e|f|", insert: "- e" },
      { startIndex: 13, remove: "- e", insert: "|" },
      { startIndex: 12, remove: "\n|", insert: "" },
    ],
  },
  {
    name: "Quoted code lines around a blank line",
    initial: "> ~~~\n> a\n>\n> b\n> ~~~\n\nc",
    edits: [
      { startIndex: 8, remove: "a", insert: "" },
      { startIndex: 10, remove: "", insert: " x" },
      { startIndex: 10, remove: " x", insert: " " },
      { startIndex: 9, remove: "> \n", insert: "" },
      { startIndex: 9, remove: "> b", insert: "> ~~~" },
    ],
  },
  {
    name: "Blocks behind the margins of an item and a quote",
    initial: "- a\n\n  b\n  - c\n\n> d\n> e",
    edits: [
      { startIndex: 8, remove: "", insert: "x" },
      { startIndex: 5, remove: "  ", insert: "\t" },
      { startIndex: 9, remove: "  ", insert: "" },
      { startIndex: 14, remove: "> ", insert: ">\t" },
      { startIndex: 3, remove: "", insert: "\n- [ ] f" },
    ],
  },
]) {
  test(`${name} match a fresh tree after each of several edits`, () => {
    const parser = createParser();
    let source = initial;
    let tree = parser.parse(source);
    for (const { startIndex, remove, insert } of edits)
      ({ source, tree } = applyEdit(
        parser,
        tree,
        source,
        startIndex,
        remove,
        insert,
      ));
  });
}

const quoteDepth = 1200;
const nestedQuotes = ">".repeat(quoteDepth);

for (const { name, source, startIndex, remove, insert } of [
  {
    name: "Removing quotes beyond the scanner capacity",
    source: `> a\n\n${nestedQuotes}b\n\n*c*`,
    startIndex: 5,
    remove: nestedQuotes,
    insert: ">",
  },
  {
    name: "Completing a surrogate pair",
    source: "a\ud83d\n\n*b*",
    startIndex: 2,
    remove: "",
    insert: "\ude00",
  },
]) {
  test(`${name} repairs the tree`, () => {
    const parser = createParser();
    const tree = parser.parse(source);
    assert.equal(tree.rootNode.hasError, true);
    applyEdit(parser, tree, source, startIndex, remove, insert);
  });
}

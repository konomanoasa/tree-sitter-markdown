import assert from "node:assert/strict";
import { test } from "node:test";
import language from "@konomanoasa/tree-sitter-markdown";
import { createParser } from "./support/parser.js";

test("Links, images and definitions have at most one destination", () => {
  for (const type of ["link", "image", "link_reference_definition"]) {
    const node = language.nodeTypeInfo.find((entry) => entry.type === type);
    assert.ok(node && "fields" in node, type);
    assert.equal(node.fields.destination?.multiple, false, type);
  }
});

for (const [name, newline] of [
  ["LF", "\n"],
  ["CR", "\r"],
  ["CRLF", "\r\n"],
]) {
  test(`${name} continues a footnote only after two trailing spaces`, () => {
    const body = `[^n]: a  ${newline}b`;
    const source = `${body} ${newline}c`;
    const root = createParser().parse(source).rootNode;
    assert.equal(root.hasError, false);
    assert.deepEqual(
      root.namedChildren.map((n) => [n.type, n.text]),
      [
        ["footnote_definition", body],
        ["paragraph", "c"],
      ],
    );
    assert.equal(
      root.descendantsOfType("hard_line_break")[0].text,
      `  ${newline}`,
    );
  });

  test(`${name} preserves both sides of a blank line and the final newline`, () => {
    const source = `猫\t🐾${newline}${newline}z${newline}`;
    const root = createParser().parse(source).rootNode;
    assert.equal(root.hasError, false);
    assert.equal(root.endIndex, source.length);
    assert.deepEqual(
      root.descendantsOfType("text").map((n) => n.text),
      ["猫\t🐾", "z"],
    );
  });
}

for (const type of ["NOTE", "TIP", "IMPORTANT", "WARNING", "CAUTION"]) {
  test(`${type} preserves its spelling before trailing spaces and a quoted list`, () => {
    const source = `> [!${type}] \t\n> - item`;
    const root = createParser().parse(source).rootNode;
    assert.equal(root.hasError, false);
    const [alert] = root.namedChildren;
    assert.equal(alert.type, "alert");
    assert.equal(alert.childForFieldName("type")?.text, type);
    assert.equal(alert.lastNamedChild?.type, "list");
  });
}

test("Only the initial BOM is skipped and NUL does not truncate the source", () => {
  const source = "\uFEFF文\0\uFEFFx";
  const root = createParser().parse(source).rootNode;
  assert.equal(root.hasError, false);
  assert.equal(root.endIndex, source.length);
  const [text] = root.descendantsOfType("text");
  assert.equal(text.startIndex, 1);
  assert.equal(text.text, source.slice(1));
});

test("NUL is read as the replacement character in labels and addresses", () => {
  const source = "[\0]: /u\n\n[\uFFFD] <http://a\0b>";
  const root = createParser().parse(source).rootNode;
  assert.equal(root.hasError, false);
  assert.equal(root.descendantsOfType("link").length, 1);
  assert.deepEqual(
    root.descendantsOfType("uri").map((n) => n.text),
    ["http://a\0b"],
  );
});

test("A surrogate is read as text only in a pair", () => {
  for (const { source, hasError } of [
    { source: "a\ud83d\ude00b", hasError: false },
    { source: "a\ud83db", hasError: true },
    { source: "a\ude00b", hasError: true },
  ]) {
    const root = createParser().parse(source).rootNode;
    assert.equal(root.hasError, hasError, JSON.stringify(source));
  }
});

test("Spaces and tabs at the end of a line belong to no text", () => {
  const root = createParser().parse("a\t\nb \t\n# c\t").rootNode;
  assert.equal(root.hasError, false);
  assert.deepEqual(
    root.descendantsOfType("text").map((n) => n.text),
    ["a", "b", "c"],
  );
});

for (const [type, block] of [
  ["paragraph", "a  \nb"],
  ["atx_heading", "# a"],
  ["atx_heading", "# a ##"],
  ["setext_heading", "a\n==="],
  ["thematic_break", "- - -"],
  ["link_reference_definition", "[a]: /u"],
  ["footnote_definition", "[^n]: a"],
  ["math_block", "$$x$$"],
  ["math_block", "$$\na\n\nb\n$$"],
  ["table", "a|b\n-|-\nc|d"],
  ["table", "a|b\n-|-\nc|d|"],
  ["fenced_code_block", "~~~\na \t\n~~~"],
  ["block_quote", "> a\n>"],
  ["list", "-"],
  ["list", "- a\n\n- [x] b"],
]) {
  test(`${type} ends at the last character of ${JSON.stringify(block)}`, () => {
    const parser = createParser();
    for (const suffix of [" \t", " \t\r\n \t\r\nnext"]) {
      const source = block + suffix;
      const root = parser.parse(source).rootNode;
      assert.equal(root.hasError, false, source);
      assert.equal(root.endIndex, source.length, source);
      const [first] = root.namedChildren;
      assert.equal(first.type, type, source);
      assert.equal(first.text, block, source);
    }
  });
}

for (const [type, block] of [
  ["indented_code_block", "    a \t"],
  ["fenced_code_block", "~~~\n> a \t"],
  ["html_block", "<div> \t"],
]) {
  test(`${type} retains trailing spaces and tabs in its body`, () => {
    const root = createParser().parse(`> ${block}\n`).rootNode;
    assert.equal(root.hasError, false);
    const [quote] = root.namedChildren;
    const [, body] = quote.namedChildren;
    assert.equal(body.type, type);
    assert.equal(body.text, block);
    assert.equal(quote.text, `> ${block}`);
  });
}

for (const [name, space] of [
  ["vertical tab", "\v"],
  ["form feed", "\f"],
]) {
  for (const [owner, source, type] of [
    ["a checkbox", `- [x]${space}a`, "task_checked"],
    ["an opening task bracket", `- [${space}] a`, "task_unchecked"],
    ["a table alignment", `a\n-${space}`, "table_alignment"],
    ["the parenthesis of a link", `[a](${space}u)`, "link_destination"],
    ["the name of a tag", `x <a${space}b>`, "inline_html"],
  ]) {
    test(`A ${name} may follow ${owner}`, () => {
      const root = createParser().parse(source).rootNode;
      assert.equal(root.hasError, false);
      assert.equal(root.descendantsOfType(type).length, 1);
    });
  }
}

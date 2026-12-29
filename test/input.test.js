import assert from "node:assert/strict";
import { test } from "node:test";
import { snapshot } from "./support/cst.js";
import { createParser } from "./support/parser.js";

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

test("a UTF-16 buffer boundary inside link text preserves the complete character", () => {
  const parser = createParser();
  const source = '[a😀\\]b]: a😀\\)b "a😀\\"b"\n';
  const index = source.indexOf("😀");
  const expectedTree = snapshot(parser.parse(source).rootNode);
  for (let bufferSize = 2; bufferSize <= index + 2; bufferSize++) {
    const root = parser.parse(source, null, { bufferSize }).rootNode;
    assert.deepEqual(
      snapshot(root),
      expectedTree,
      JSON.stringify({ source, bufferSize }),
    );
    assert.equal(root.hasError, false);
    assert.deepEqual(root.descendantsOfType("syntax_issue"), []);
    assert.equal(root.descendantForIndex(index).text, "a😀");
  }
});

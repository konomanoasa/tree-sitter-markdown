import assert from "node:assert/strict";
import { test } from "node:test";
import language from "@konomanoasa/tree-sitter-markdown";

test("Links, images and definitions have at most one destination", () => {
  for (const type of ["link", "image", "link_reference_definition"]) {
    const node = language.nodeTypeInfo.find((entry) => entry.type === type);
    assert.ok(node && "fields" in node, type);
    assert.equal(node.fields.destination?.multiple, false, type);
  }
});

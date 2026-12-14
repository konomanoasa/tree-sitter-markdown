import assert from "node:assert/strict";
import { mkdtempDisposableSync, readdirSync, readFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, relative, resolve } from "node:path";
import { pathToFileURL } from "node:url";

const root = resolve(process.argv[2] ?? join(import.meta.dirname, ".."));
const { generateParser } = await import(
  pathToFileURL(join(root, "scripts", "tree-sitter.js")).href
);
using output = mkdtempDisposableSync(join(tmpdir(), "markdown-generated-"));
generateParser(output.path);
const files = readdirSync(output.path, { recursive: true, withFileTypes: true })
  .filter((entry) => entry.isFile())
  .map((entry) => relative(output.path, join(entry.parentPath, entry.name)))
  .sort();
assert.deepEqual(files, [
  "characters.h",
  "entities.h",
  "grammar.json",
  "node-types.json",
  "parser.c",
  "tokens.h",
  join("tree_sitter", "alloc.h"),
  join("tree_sitter", "array.h"),
  join("tree_sitter", "parser.h"),
]);
for (const file of files) {
  assert.ok(
    readFileSync(join(output.path, file)).equals(
      readFileSync(join(root, "src", file)),
    ),
    `Regenerate src/${file}`,
  );
}

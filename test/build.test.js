import assert from "node:assert/strict";
import {
  mkdirSync,
  mkdtempDisposableSync,
  readFileSync,
  symlinkSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import {
  assertMetadata,
  configuration,
  referencePlatform,
  root,
  run,
  unpackNpmArchive,
} from "./support/build.js";

test("npm metadata identifies the configured Markdown grammar", {
  skip: !referencePlatform,
}, () => {
  const manifest = JSON.parse(readFileSync(join(root, "package.json"), "utf8"));
  const lock = JSON.parse(
    readFileSync(join(root, "package-lock.json"), "utf8"),
  );
  assert.equal(manifest.name, "@konomanoasa/tree-sitter-markdown");
  assert.equal(lock.packages[""].name, manifest.name);
  assert.equal(lock.packages[""].version, manifest.version);
  assert.equal(configuration.grammars.length, 1);
  const [grammar] = configuration.grammars;
  assert.equal(grammar.name, "markdown");
  assert.equal(grammar.scope, "text.markdown");
  assert.deepEqual(grammar["file-types"], ["md"]);
  assertMetadata(
    manifest.version,
    manifest.description,
    manifest.license,
    manifest.repository.replace(/^git\+|\.git$/g, ""),
  );
});

test("The npm archive regenerates the parser, node types, tokens and character tables", {
  skip: !referencePlatform,
}, () => {
  using scratch = mkdtempDisposableSync(join(tmpdir(), "markdown-package-"));
  const source = unpackNpmArchive(scratch.path);
  const modules = join(scratch.path, "node_modules");
  mkdirSync(modules);
  const cli = dirname(
    fileURLToPath(import.meta.resolve("tree-sitter-cli/package.json")),
  );
  symlinkSync(cli, join(modules, "tree-sitter-cli"), "junction");
  run(process.execPath, [join(root, "scripts/check-generated.js"), source]);
});

import assert from "node:assert/strict";
import {
  mkdirSync,
  mkdtempDisposableSync,
  readFileSync,
  writeFileSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { createTreeSitter } from "../../scripts/tree-sitter.js";
import { unpackNpmArchive } from "../support/build.js";

const buildTimeoutMs = 180_000;
const parseTimeoutMs = 60_000;

test("Wasm parsers build from the npm archive", async (t) => {
  using scratch = mkdtempDisposableSync(join(tmpdir(), "wasm-dist-"));
  const source = unpackNpmArchive(scratch.path);
  const { grammars } = JSON.parse(
    readFileSync(join(source, "tree-sitter.json"), "utf8"),
  );
  assert.ok(grammars.length > 0);
  const directory = process.env.TREE_SITTER_WASM_OUTPUT_DIR;
  if (directory) mkdirSync(directory);
  using runner = createTreeSitter(source);
  for (const { name, path, scope } of grammars) {
    await t.test(`${name} exports its language and parses empty input`, () => {
      const output = join(runner.library, `${name}.wasm`);
      const build = runner.run(["build", "--wasm", "--output", output, path], {
        timeout: buildTimeoutMs,
        env: { XDG_CACHE_HOME: process.env.XDG_CACHE_HOME ?? runner.directory },
      });
      assert.ifError(build.error);
      assert.equal(build.status, 0, build.stdout + build.stderr);

      const bytes = readFileSync(output);
      const module = new WebAssembly.Module(bytes);
      assert.ok(
        WebAssembly.Module.exports(module).some(
          (entry) =>
            entry.name === `tree_sitter_${name}` && entry.kind === "function",
        ),
      );

      const parse = runner.run(
        [
          "parse",
          "--wasm",
          "--config-path",
          runner.configPath,
          "--scope",
          scope,
        ],
        { input: "", timeout: parseTimeoutMs },
      );
      assert.ifError(parse.error);
      assert.ok(parse.status === 0 || parse.status === 1, parse.stderr);
      assert.match(
        parse.stdout.trimStart(),
        /^\(\S+ \[0, 0\] - \[0, 0\]/,
        parse.stderr,
      );
      if (directory) {
        const file = `tree-sitter-${name.replaceAll("_", "-")}.wasm`;
        writeFileSync(join(directory, file), bytes, { flag: "wx" });
      }
    });
  }
});

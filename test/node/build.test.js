import assert from "node:assert/strict";
import {
  copyFileSync,
  mkdtempDisposableSync,
  readFileSync,
  realpathSync,
  writeFileSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import {
  assertLicenses,
  packNpmArchive,
  run,
  runNpm,
} from "../support/build.js";

test("npm archives build installable Node.js bindings with their public API", () => {
  const temporaryRoot =
    process.platform === "win32"
      ? process.env.RUNNER_TEMP || tmpdir()
      : tmpdir();
  using scratch = mkdtempDisposableSync(join(temporaryRoot, "node-"));
  const directory = scratch.path;
  const { name, filename } = packNpmArchive(directory);
  const archive = realpathSync(join(directory, filename));
  writeFileSync(
    join(directory, "package.json"),
    JSON.stringify({
      private: true,
      type: "module",
      allowScripts: {
        [`file:${archive.replaceAll("\\", "/")}`]: true,
        "tree-sitter": true,
      },
    }),
  );
  runNpm(["install", archive], directory);
  const installed = join(directory, "node_modules", name);
  assertLicenses(installed);
  const manifest = JSON.parse(
    readFileSync(join(installed, "package.json"), "utf8"),
  );
  const types = manifest.exports["."].types;
  assert.ok(readFileSync(join(installed, types), "utf8").trim().length > 0);
  copyFileSync(
    join(import.meta.dirname, "bindings.test.js"),
    join(directory, "bindings.test.js"),
  );
  const output = run(
    process.execPath,
    ["--test-reporter=tap", "bindings.test.js"],
    directory,
  );
  assert.match(output, /^# pass [1-9][0-9]*$/m);
});

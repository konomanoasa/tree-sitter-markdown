import assert from "node:assert/strict";
import {
  copyFileSync,
  mkdirSync,
  mkdtempDisposableSync,
  writeFileSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { basename, join } from "node:path";
import { test } from "node:test";
import {
  assertLicenses,
  assertMetadata,
  distributionName,
  findArchive,
  referencePlatform,
  root,
  run,
  unpackNpmArchive,
} from "../support/build.js";

function packageMetadata(cwd) {
  const { packages } = JSON.parse(
    run(
      "cargo",
      [
        "metadata",
        "--locked",
        "--offline",
        "--no-deps",
        "--format-version",
        "1",
      ],
      cwd,
    ),
  );
  assert.equal(packages.length, 1);
  return packages[0];
}

function unpackCargoArchive(directory) {
  const target = join(directory, "cargo-package");
  run("cargo", [
    "package",
    "--locked",
    "--offline",
    "--allow-dirty",
    "--no-verify",
    "--target-dir",
    target,
  ]);
  const output = join(target, "package");
  const archive = findArchive(output, ".crate");
  const extracted = join(output, "cargo");
  mkdirSync(extracted);
  run("tar", ["-xf", basename(archive), "-C", "cargo"], output);
  const source = join(extracted, basename(archive, ".crate"));
  assertLicenses(source);
  return source;
}

function createConsumer(consumer, source) {
  const crate = packageMetadata(source);
  const runtime = crate.dependencies.find(
    ({ name, kind }) => name === "tree-sitter" && kind === "dev",
  );
  const bindings = crate.targets.find(
    ({ name, kind }) => name === "bindings" && kind.includes("test"),
  );
  assert.ok(runtime, "Cargo.toml must declare the Tree-sitter test runtime");
  assert.ok(bindings, "Cargo.toml must declare the bindings integration test");

  mkdirSync(join(consumer, "tests"), { recursive: true });
  copyFileSync(bindings.src_path, join(consumer, "tests/bindings.rs"));
  writeFileSync(
    join(consumer, "Cargo.toml"),
    [
      "[package]",
      'name = "grammar-consumer"',
      'version = "0.0.0"',
      'edition = "2024"',
      "[dependencies]",
      `${crate.name} = { path = ${JSON.stringify(source)} }`,
      `tree-sitter = ${JSON.stringify(runtime.req)}`,
      "",
    ].join("\n"),
  );
}

test("Rust metadata matches the grammar and license", {
  skip: !referencePlatform,
}, () => {
  const crate = packageMetadata(root);
  assert.equal(crate.name, distributionName);
  assertMetadata(
    crate.version,
    crate.description,
    crate.license,
    crate.repository,
  );
});

test("a Rust consumer builds and uses the bindings from npm and Cargo archives", async (t) => {
  using scratch = mkdtempDisposableSync(join(tmpdir(), "rust-dist-"));
  const directory = scratch.path;
  for (const [format, unpack] of Object.entries({
    npm: unpackNpmArchive,
    cargo: unpackCargoArchive,
  })) {
    await t.test(format, () => {
      const source = unpack(directory);
      const consumer = join(directory, format);
      createConsumer(consumer, source);
      if (format === "cargo")
        copyFileSync(join(source, "Cargo.lock"), join(consumer, "Cargo.lock"));
      const output = run(
        "cargo",
        [
          "test",
          "--offline",
          "--target-dir",
          join(directory, "build"),
          "--test",
          "bindings",
        ],
        consumer,
      );
      assert.match(output, /^test result: ok[.] [1-9][0-9]* passed;/m);
    });
  }
});

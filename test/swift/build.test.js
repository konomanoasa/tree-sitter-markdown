import assert from "node:assert/strict";
import { cpSync, mkdtempDisposableSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import {
  assertLicenses,
  configuration,
  packageName,
  referencePlatform,
  run,
  unpackNpmArchive,
} from "../support/build.js";

test("a Swift package uses all public grammars and their highlights from the npm archive", () => {
  using scratch = mkdtempDisposableSync(join(tmpdir(), "swift-dist-"));
  const directory = scratch.path;
  const source = unpackNpmArchive(directory);
  assertLicenses(source);

  const moduleName = packageName
    .split("-")
    .map((part) => part[0].toUpperCase() + part.slice(1))
    .join("");
  const manifest = JSON.parse(
    run("swift", ["package", "dump-package"], source),
  );
  if (referencePlatform) {
    assert.equal(manifest.name, moduleName);
    assert.equal(manifest.cLanguageStandard, "c17");
    const libraries = manifest.targets.filter(({ type }) => type === "regular");
    assert.equal(libraries.length, 1);
    assert.equal(libraries[0].name, manifest.name);
    const path =
      configuration.grammars.length === 1
        ? "queries"
        : "bindings/swift/queries";
    assert.deepEqual(libraries[0].resources, [{ path, rule: { copy: {} } }]);
  }
  const runtime = manifest.dependencies
    .flatMap(({ sourceControl }) => sourceControl)
    .find(({ identity }) => identity === "swift-tree-sitter");
  const version = runtime?.requirement.exact?.[0];
  assert.ok(version, "Package.swift must pin the SwiftTreeSitter test runtime");

  const bindings = "test/swift/bindings.test.swift";
  cpSync(join(source, bindings), join(directory, bindings));
  writeFileSync(
    join(directory, "Package.swift"),
    `// swift-tools-version: 6.0
import PackageDescription

let package = Package(
  name: "GrammarConsumer",
  dependencies: [
    .package(path: "package"),
    .package(url: "https://github.com/tree-sitter/swift-tree-sitter", exact: "${version}"),
  ],
  targets: [
    .testTarget(
      name: "ConsumerTests",
      dependencies: [
        .product(name: "${moduleName}", package: "package"),
        .product(name: "SwiftTreeSitter", package: "swift-tree-sitter"),
      ],
      path: "test/swift"
    )
  ]
)
`,
  );
  const output = run("swift", ["test", "--disable-swift-testing"], directory);
  assert.match(output, /Executed [1-9][0-9]* tests?, with 0 failures/);
});

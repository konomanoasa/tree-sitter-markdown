import { mkdtempDisposableSync, readFileSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import {
  configureClangd,
  diagnosticTimeoutMs,
  llvmCommands,
  run,
} from "./configure-clangd.js";
import { root, tokenName } from "./tree-sitter.js";

const binding = "test/c/bindings.test.c";
const cSources = [
  "bindings/c/tree_sitter/tree-sitter-markdown.h",
  "bindings/swift/markdown.h",
  "src/scanner.c",
  binding,
  "test/scanner.test.c",
];
const sources = [
  ...cSources,
  "bindings/node/binding.cc",
  "bindings/python/binding.c",
];
const warnings = ["-Wall", "-Wextra", "-Werror", "-pedantic"];

function versionMajor(command) {
  const version = run(command, ["--version"], { stdio: "pipe" }).stdout;
  const match = version.match(/version ([0-9]+)/);
  if (match === null)
    throw new Error(`Cannot determine the version of ${command}.`);
  return Number(match[1]);
}

function checkExternalTokenOrder(clang, directory) {
  const grammar = JSON.parse(
    readFileSync(join(root, "src/grammar.json"), "utf8"),
  );
  const assertions = grammar.externals.map(
    (external, index) =>
      `typedef char external_${index}[${tokenName(external)} == ${index} ? 1 : -1];`,
  );
  assertions.push(
    `typedef char external_count[TOKEN_COUNT == ${grammar.externals.length} ? 1 : -1];`,
  );
  const path = join(directory, "token-order.c");
  writeFileSync(path, ['#include "tokens.h"', ...assertions, ""].join("\n"));
  for (const standard of ["c99", "c17"])
    run(clang, [
      `-std=${standard}`,
      ...warnings,
      "-Isrc",
      "-fsyntax-only",
      path,
    ]);
}

function main(args) {
  const [mode] = args;
  if (
    args.length > 1 ||
    (mode && !["--write", "--test", "--sanitize"].includes(mode))
  ) {
    throw new Error(
      "Usage: node scripts/check-c.js [--write | --test | --sanitize]",
    );
  }
  const testing = mode === "--test" || mode === "--sanitize";
  const { clang, clangd, clangFormat } = llvmCommands(testing);
  if (
    !testing &&
    new Set([clang, clangd, clangFormat].map(versionMajor)).size !== 1
  )
    throw new Error(
      "clang, clangd, and clang-format must use the same LLVM major version.",
    );
  if (mode === "--write") {
    run(clangFormat, ["-i", ...sources]);
    return;
  }
  if (!mode) {
    configureClangd(clang);
    const runtime = readFileSync(
      join(root, ".cmake-build", "runtime-prefix.txt"),
      "utf8",
    ).trim();
    for (const source of cSources) {
      const includes =
        source === binding
          ? ["-Ibindings/c", "-isystem", join(runtime, "include")]
          : ["-Isrc"];
      run(clang, [
        "-std=c17",
        ...warnings,
        ...includes,
        "-fsyntax-only",
        source,
      ]);
    }
    for (const source of sources) {
      run(clangd, ["--log=error", "--tweaks=", `--check=${source}`], {
        timeout: diagnosticTimeoutMs,
      });
    }
    run(clangFormat, ["--dry-run", "--Werror", ...sources]);
    return;
  }
  using temporary = mkdtempDisposableSync(join(tmpdir(), "markdown-scanner-"));
  checkExternalTokenOrder(clang, temporary.path);
  const sanitizers =
    mode === "--sanitize"
      ? [
          "-fsanitize=address,undefined",
          "-fno-sanitize-recover=undefined",
          "-fno-omit-frame-pointer",
          "-g",
        ]
      : [];
  for (const standard of ["c99", "c17"]) {
    const binary = join(
      temporary.path,
      process.platform === "win32" ? "scanner.exe" : "scanner",
    );
    run(clang, [
      `-std=${standard}`,
      ...sanitizers,
      ...warnings,
      "-Isrc",
      "test/scanner.test.c",
      "-o",
      binary,
    ]);
    run(binary, []);
    console.log(`markdown: scanner tests passed (${standard.toUpperCase()})`);
  }
}

if (import.meta.main) {
  try {
    main(process.argv.slice(2));
  } catch (error) {
    console.error(error instanceof Error ? error.message : String(error));
    process.exitCode = 1;
  }
}

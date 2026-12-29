import { mkdtempDisposableSync, readFileSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import {
  configureClangd,
  diagnosticTimeoutMs,
  llvmCommands,
  run,
} from "./configure-clangd.js";
import { tokenName } from "./generate.js";
import { packageName, root } from "./tree-sitter.js";

const standards = ["c99", "c17"];
const warnings = ["-Wall", "-Wextra", "-Werror", "-pedantic"];
const sanitizer = [
  "-O1",
  "-g",
  "-fsanitize=address,undefined",
  "-fno-sanitize-recover=all",
  "-fno-omit-frame-pointer",
];
const scanner = "src/scanner.c";
const scannerContract = "test/scanner.test.c";
const sources = [
  "bindings/c/tree_sitter/tree-sitter-markdown.h",
  "bindings/node/binding.cc",
  "bindings/python/binding.c",
  "bindings/swift/markdown.h",
  scanner,
  "test/c/bindings.test.c",
  scannerContract,
];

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
  for (const standard of standards)
    run(clang, [
      `-std=${standard}`,
      ...warnings,
      "-I",
      "src",
      "-fsyntax-only",
      path,
    ]);
}

function checkAllocatorSymbols(clang, source) {
  using directory = mkdtempDisposableSync(
    join(tmpdir(), `${packageName}-scanner-`),
  );
  const object = join(directory.path, "scanner.o");
  run(clang, [
    "-std=c17",
    ...warnings,
    "-DTREE_SITTER_REUSE_ALLOCATOR",
    "-c",
    source,
    "-o",
    object,
  ]);
  const nm = process.platform === "win32" ? "llvm-nm" : "nm";
  const { stdout } = run(nm, ["-u", object], { stdio: "pipe" });
  const symbols = new Set(
    stdout
      .trim()
      .split(/\r?\n/)
      .map((line) => line.trim().split(/\s+/).at(-1)?.replace(/^_/, "")),
  );
  const allocators = ["malloc", "calloc", "realloc", "free"];
  if (allocators.some((name) => symbols.has(name)))
    throw new Error(`${source} bypasses the Tree-sitter allocator.`);
  if (!allocators.some((name) => symbols.has(`ts_current_${name}`)))
    throw new Error(`${source} does not reference the Tree-sitter allocator.`);
}

function checkDiagnostics(clang, clangd) {
  configureClangd(clang);
  for (const source of sources) {
    run(clangd, ["--log=error", "--tweaks=", `--check=${source}`], {
      timeout: diagnosticTimeoutMs,
    });
  }
  checkAllocatorSymbols(clang, scanner);
}

function testScanner(clang, sanitize) {
  using directory = mkdtempDisposableSync(
    join(tmpdir(), `${packageName}-scanner-`),
  );
  const binary = join(
    directory.path,
    process.platform === "win32" ? "scanner.exe" : "scanner",
  );
  checkExternalTokenOrder(clang, directory.path);
  for (const standard of standards) {
    const flags = [`-std=${standard}`, ...warnings];
    run(clang, [...flags, "-fsyntax-only", scanner]);
    for (const reuse of [false, true]) {
      run(clang, [
        ...flags,
        ...(sanitize ? sanitizer : []),
        ...(reuse ? ["-DTREE_SITTER_REUSE_ALLOCATOR"] : []),
        scannerContract,
        "-o",
        binary,
      ]);
      run(binary, []);
    }
  }
}

function main(args) {
  const [mode] = args;
  if (
    args.length > 1 ||
    ![undefined, "--write", "--test", "--sanitize"].includes(mode)
  )
    throw new Error(
      "Usage: node scripts/check-c.js [--write | --test | --sanitize]",
    );
  const testing = mode === "--test" || mode === "--sanitize";
  const { clang, clangd, clangFormat } = llvmCommands(testing);
  if (testing) {
    testScanner(clang, mode === "--sanitize");
    return;
  }
  if (new Set([clang, clangd, clangFormat].map(versionMajor)).size !== 1)
    throw new Error(
      "clang, clangd, and clang-format must use the same LLVM major version.",
    );
  if (mode === "--write") {
    run(clangFormat, ["-i", ...sources]);
    return;
  }
  checkDiagnostics(clang, clangd);
  run(clangFormat, ["--dry-run", "--Werror", ...sources]);
}

if (import.meta.main) {
  try {
    main(process.argv.slice(2));
  } catch (error) {
    console.error(error instanceof Error ? error.message : String(error));
    process.exitCode = 1;
  }
}

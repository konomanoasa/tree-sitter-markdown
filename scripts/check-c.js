import { spawnSync } from "node:child_process";
import {
  accessSync,
  constants,
  mkdtempDisposableSync,
  readFileSync,
  realpathSync,
  statSync,
  writeFileSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { delimiter, dirname, isAbsolute, join } from "node:path";
import { root, tokenName } from "./tree-sitter.js";

const binding = "test/c/bindings.test.c";
const sources = [
  "bindings/c/tree_sitter/tree-sitter-markdown.h",
  "bindings/go/scanner.c",
  "bindings/swift/markdown.h",
  "src/scanner.c",
  binding,
  "test/scanner.test.c",
];
const warnings = ["-Wall", "-Wextra", "-Werror", "-pedantic"];

const commandTimeoutMs = 60_000;
const diagnosticTimeoutMs = 180_000;
const commandOutputLimitBytes = 64 * 1024 * 1024;

function run(command, args, options = {}) {
  const result = spawnSync(command, args, {
    cwd: root,
    encoding: "utf8",
    timeout: commandTimeoutMs,
    killSignal: "SIGKILL",
    maxBuffer: commandOutputLimitBytes,
    stdio: "inherit",
    ...options,
  });
  if (result.error) {
    throw new Error(`${command} ${args.join(" ")}: ${result.error.message}`, {
      cause: result.error,
    });
  }
  if (result.status !== 0) {
    const diagnostics = (result.stderr || result.stdout || "").trim();
    const outcome = result.signal
      ? `terminated by ${result.signal}`
      : `failed with status ${result.status}`;
    throw new Error(
      `${command} ${args.join(" ")} ${outcome}${diagnostics ? `\n${diagnostics}` : ""}`,
    );
  }
  return result;
}

function executableCandidates(name) {
  if (process.platform !== "win32") return [name];
  const extensions = (process.env.PATHEXT ?? ".EXE;.CMD;.BAT")
    .split(";")
    .filter(Boolean)
    .map((extension) => extension.toLowerCase());
  if (extensions.some((extension) => name.toLowerCase().endsWith(extension)))
    return [name];
  return [name, ...extensions.map((extension) => name + extension)];
}

function isExecutable(path) {
  try {
    accessSync(path, constants.X_OK);
    return statSync(path).isFile();
  } catch {
    return false;
  }
}

function findExecutable(name, directories) {
  if (isAbsolute(name) || name.includes("/") || name.includes("\\")) {
    if (isExecutable(name)) return name;
    throw new Error(`Cannot execute ${name}.`);
  }
  for (const directory of directories) {
    for (const candidate of executableCandidates(name)) {
      const path = join(directory, candidate);
      if (isExecutable(path)) return path;
    }
  }
  throw new Error(`Cannot find ${name} on PATH.`);
}

function versionMajor(command) {
  const version = run(command, ["--version"], { stdio: "pipe" }).stdout;
  const match = version.match(/version ([0-9]+)/);
  if (match === null)
    throw new Error(`Cannot determine the version of ${command}.`);
  return Number(match[1]);
}

function llvmCommands() {
  const directories = (process.env.PATH ?? "").split(delimiter);
  const clangFormat = findExecutable(
    process.env.CLANG_FORMAT ?? "clang-format",
    directories,
  );
  const directory = dirname(realpathSync(clangFormat));
  return {
    clang: findExecutable(
      process.env.CLANG ?? "clang",
      process.env.CLANG === undefined ? [directory] : directories,
    ),
    clangd: findExecutable(
      process.env.CLANGD ?? "clangd",
      process.env.CLANGD === undefined ? [directory] : directories,
    ),
    clangFormat,
  };
}

export function configureCBinding() {
  const directory = join(root, ".cmake-build");
  run(
    "cmake",
    [
      "-S",
      root,
      "-B",
      directory,
      "-DTREE_SITTER_BUILD_C_TEST=ON",
      ...(process.platform === "win32"
        ? ["-G", "Ninja", `-DCMAKE_C_COMPILER=${process.env.CC ?? "clang"}`]
        : []),
    ],
    { timeout: diagnosticTimeoutMs },
  );
  return directory;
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
  const { clang, clangd, clangFormat } = testing
    ? {
        clang: findExecutable(
          process.env.CC ?? "clang",
          (process.env.PATH ?? "").split(delimiter),
        ),
        clangd: "",
        clangFormat: "",
      }
    : llvmCommands();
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
    const runtime = readFileSync(
      join(configureCBinding(), "runtime-prefix.txt"),
      "utf8",
    ).trim();
    for (const source of sources) {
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

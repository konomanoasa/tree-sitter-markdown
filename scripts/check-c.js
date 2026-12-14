import { execFileSync } from "node:child_process";
import { mkdtempDisposableSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { root } from "./tree-sitter.js";

const sources = ["src/scanner.c", "test/scanner.test.c"];
const warnings = ["-Wall", "-Wextra", "-Werror", "-pedantic"];

function tool(name, override) {
  if (process.platform === "darwin")
    return join("/opt/homebrew/opt/llvm/bin", name);
  return override ?? name;
}

function run(command, args) {
  execFileSync(command, args, { cwd: root, stdio: "inherit" });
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
  const clang = tool("clang", process.env.CLANG);
  const formatter = tool("clang-format", process.env.CLANG_FORMAT);
  if (mode === "--write") {
    run(formatter, ["-i", ...sources]);
    return;
  }
  if (!mode) {
    for (const source of sources) {
      run(clang, ["-std=c17", ...warnings, "-Isrc", "-fsyntax-only", source]);
      run(tool("clangd", process.env.CLANGD), [
        "--log=error",
        `--check=${join(root, source)}`,
      ]);
    }
    run(formatter, ["--dry-run", "--Werror", ...sources]);
    return;
  }
  using temporary = mkdtempDisposableSync(join(tmpdir(), "markdown-scanner-"));
  const compile = process.env.CC ?? clang;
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
    run(compile, [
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

main(process.argv.slice(2));

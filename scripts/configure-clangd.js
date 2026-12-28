import { spawnSync } from "node:child_process";
import {
  accessSync,
  constants,
  readFileSync,
  realpathSync,
  statSync,
  writeFileSync,
} from "node:fs";
import { delimiter, dirname, isAbsolute, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { root } from "./tree-sitter.js";

const commandTimeoutMs = 60_000;
export const diagnosticTimeoutMs = 180_000;
const commandOutputLimitBytes = 64 * 1024 * 1024;

export function run(command, args, options = {}) {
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

export function llvmCommands(testing = false) {
  const directories = (process.env.PATH ?? "").split(delimiter);
  if (testing)
    return {
      clang: findExecutable(process.env.CC ?? "clang", directories),
      clangd: "",
      clangFormat: "",
    };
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

function readCommands(directory) {
  return JSON.parse(
    readFileSync(join(directory, "compile_commands.json"), "utf8"),
  );
}

function nodeBindingCommand() {
  run(process.execPath, [
    fileURLToPath(import.meta.resolve("node-gyp/bin/node-gyp.js")),
    "configure",
    "--",
    "-f",
    "compile_commands_json",
  ]);
  const file = join(root, "bindings/node/binding.cc");
  const command = readCommands(join(root, "build/Release")).find(
    (entry) => resolve(root, entry.directory, entry.file) === file,
  );
  if (!command)
    throw new Error(`node-gyp did not generate a command for ${file}.`);
  return { ...command, directory: resolve(root, command.directory) };
}

function cCommand(clang, file, flags = []) {
  return {
    directory: root,
    file,
    arguments: [clang, "-std=c17", ...flags, "-c", file],
  };
}

function pythonBindingCommand(clang) {
  const { stdout } = run(
    "uv",
    [
      "run",
      "--no-sync",
      "python",
      "-c",
      "import json, sysconfig; print(json.dumps(sysconfig.get_paths()))",
    ],
    { stdio: "pipe" },
  );
  const { include, platinclude } = JSON.parse(stdout);
  const includes = [...new Set([include, platinclude])];
  return cCommand(
    clang,
    "bindings/python/binding.c",
    includes.flatMap((path) => ["-I", path]),
  );
}

export function configureClangd(clang) {
  const commands = [
    ...readCommands(configureCBinding()),
    nodeBindingCommand(),
    pythonBindingCommand(clang),
    cCommand(clang, "test/scanner.test.c"),
  ];
  writeFileSync(
    join(root, "compile_commands.json"),
    `${JSON.stringify(commands, null, 2)}\n`,
  );
}

if (import.meta.main) {
  try {
    if (process.argv.length > 2)
      throw new Error("Usage: node scripts/configure-clangd.js");
    configureClangd(llvmCommands().clang);
  } catch (error) {
    console.error(error instanceof Error ? error.message : String(error));
    process.exitCode = 1;
  }
}

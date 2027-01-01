import assert from "node:assert/strict";
import {
  mkdtempDisposableSync,
  readFileSync,
  realpathSync,
  writeFileSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { delimiter, join } from "node:path";
import { test } from "node:test";
import { configureCBinding } from "../../scripts/configure-clangd.js";
import {
  configuration,
  packageName,
  referencePlatform,
  run,
  unpackNpmArchive,
} from "../support/build.js";

const windows = process.platform === "win32";
const compiler = process.env.CC ?? "clang";
const binding = join(import.meta.dirname, "bindings.test.c");
const runtime = readFileSync(
  join(configureCBinding(), "runtime-prefix.txt"),
  "utf8",
).trim();

function prependPath(...directories) {
  return { PATH: [...directories, process.env.PATH].join(delimiter) };
}

function makeEnvironment() {
  if (!windows) return {};
  const root = process.env.MSYS2_ROOT;
  assert.ok(root, "Set MSYS2_ROOT to the MSYS2 installation directory.");
  return prependPath(join(root, "clang64", "bin"), join(root, "usr", "bin"));
}

function installGrammar(build, directory) {
  const source = unpackNpmArchive(directory);
  const prefix = join(directory, "install");
  if (build === "CMake") {
    run(
      "cmake",
      [
        "-S",
        source,
        "-B",
        "build",
        "-DBUILD_SHARED_LIBS=OFF",
        "-DCMAKE_INSTALL_LIBDIR=lib",
        `-DCMAKE_INSTALL_PREFIX=${prefix}`,
        ...(windows ? [] : [`-DCMAKE_C_COMPILER=${compiler}`]),
      ],
      directory,
    );
    run(
      "cmake",
      ["--build", "build", "--config", "Release", "--target", "install"],
      directory,
    );
  } else {
    const env = makeEnvironment();
    const args = windows ? [] : [`CC=${compiler}`];
    run("make", args, source, env);
    run(
      "make",
      ["install", ...args, `PREFIX=${prefix.replaceAll("\\", "/")}`],
      source,
      env,
    );
  }

  const lib = join(prefix, "lib");
  const pc = join(lib, "pkgconfig", `${packageName}.pc`);
  if (referencePlatform) {
    const { metadata } = configuration;
    const lines = readFileSync(pc, "utf8").split(/\r?\n/);
    assert.ok(lines.includes(`Name: ${packageName}`));
    assert.ok(lines.includes(`Version: ${metadata.version}`));
    assert.ok(lines.includes(`Description: ${metadata.description}`));
    assert.ok(lines.includes(`URL: ${metadata.links.repository}`));
  }
  return { prefix, lib, pc };
}

function buildWindowsConsumer(build, directory) {
  const binary = join(directory, "consumer.exe");
  const { prefix, lib } = installGrammar(build, directory);
  const library =
    build === "CMake" ? `${packageName}.lib` : `lib${packageName}.dll.a`;
  run(
    compiler,
    [
      "--driver-mode=cl",
      "/std:c17",
      "/MD",
      `/Fe:${binary}`,
      binding,
      `/I${join(prefix, "include")}`,
      `/I${join(runtime, "include")}`,
      join(lib, library),
      join(runtime, "lib", "tree-sitter.lib"),
    ],
    directory,
  );
  return {
    binary,
    prefix,
    env: prependPath(join(prefix, "bin"), join(runtime, "bin")),
  };
}

function buildPkgConfigConsumer(build, directory) {
  const binary = join(directory, "consumer");
  const { prefix, lib, pc } = installGrammar(build, directory);
  const installed = run(
    "pkg-config",
    ["--variable=prefix", pc],
    directory,
  ).trim();
  assert.equal(realpathSync(installed), realpathSync(prefix));
  const flags = run(
    "pkg-config",
    ["--cflags", "--libs", pc, join(runtime, "lib/pkgconfig/tree-sitter.pc")],
    directory,
  );
  writeFileSync(join(directory, "flags.rsp"), flags);
  run(
    compiler,
    ["-std=c17", binding, "-o", binary, "@flags.rsp", `-Wl,-rpath,${lib}`],
    directory,
  );
  return { binary, prefix, env: {} };
}

const buildConsumer = windows ? buildWindowsConsumer : buildPkgConfigConsumer;

for (const build of ["CMake", "Make"]) {
  test(`a C consumer uses the bindings and highlights installed by ${build} from the npm archive`, () => {
    using scratch = mkdtempDisposableSync(join(tmpdir(), "c-dist-"));
    const { binary, prefix, env } = buildConsumer(build, scratch.path);
    const names = configuration.grammars.map(({ name }) => name);
    const highlights = names.map((name) =>
      join(prefix, "share/tree-sitter/queries", name, "highlights.scm"),
    );
    assert.deepEqual(
      run(binary, highlights, scratch.path, env).trim().split(/\r?\n/),
      names,
    );
  });
}

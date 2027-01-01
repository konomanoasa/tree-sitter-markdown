import assert from "node:assert/strict";
import { existsSync, mkdtempDisposableSync, readFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { copyFiles } from "../../scripts/tree-sitter.js";
import {
  assertLicenses,
  assertMetadata,
  configuration,
  distributionName,
  execute,
  findArchive,
  licenseFiles,
  packageName,
  referencePlatform,
  root,
  run,
  unpackNpmArchive,
} from "../support/build.js";

const policy = "PARSING_POLICY.md";
const hasPolicy = existsSync(join(root, policy));

function readPythonJson(...lines) {
  return JSON.parse(
    run("uv", ["run", "--no-sync", "python", "-c", lines.join("\n")]),
  );
}

function buildArchives(directory, python) {
  const source = join(directory, "source");
  copyFiles(
    [
      ...licenseFiles,
      ...(hasPolicy ? [policy] : []),
      "README.md",
      "bindings/python",
      ...(existsSync(join(root, "common")) ? ["common"] : []),
      "pyproject.toml",
      "setup.py",
      ...configuration.grammars.flatMap(({ path, highlights }) => [
        join(path, "src"),
        highlights,
      ]),
    ],
    source,
  );

  const build = ["build", "--no-sources", "--python", python];
  run("uv", [...build, "--out-dir", directory, source]);
  const npmOutput = join(directory, "npm-wheel");
  run("uv", [
    ...build,
    "--wheel",
    "--out-dir",
    npmOutput,
    unpackNpmArchive(directory),
  ]);
  return {
    sdist: findArchive(directory, ".tar.gz"),
    wheel: findArchive(directory, ".whl"),
    npm: findArchive(npmOutput, ".whl"),
  };
}

function checkInstallation(environment, executable) {
  if (hasPolicy) {
    assert.deepEqual(
      readFileSync(join(environment, "share", "doc", distributionName, policy)),
      readFileSync(join(root, policy)),
    );
  }
  const result = execute(
    executable,
    ["-I", join(import.meta.dirname, "bindings.test.py")],
    environment,
    0,
  );
  assert.match(result.stderr, /^Ran [1-9][0-9]* tests? in /m);
  assert.match(result.stderr, /^OK$/m);

  const licenses = run(
    executable,
    [
      "-I",
      "-c",
      [
        "from importlib.metadata import distribution",
        "from importlib.resources import files",
        "from sys import argv",
        "assert not files(argv[2]).joinpath('binding.c').is_file()",
        "dist = distribution(argv[1])",
        "print(next(p.locate().parent for p in dist.files if p.parts[-2:] == ('licenses', 'LICENSE')))",
      ].join("\n"),
      distributionName,
      packageName.replaceAll("-", "_"),
    ],
    environment,
  );
  assertLicenses(licenses.trim());
}

test("Python distribution metadata matches the configured grammar", {
  skip: !referencePlatform,
}, () => {
  const project = readPythonJson(
    "import json, tomllib",
    "with open('pyproject.toml', 'rb') as manifest:",
    "    print(json.dumps(tomllib.load(manifest)['project']))",
  );
  assert.equal(project.name, distributionName);
  assertMetadata(
    project.version,
    project.description,
    project.license,
    project.urls?.Repository,
  );
});

test("Python archives install the public binding in isolated environments", async (t) => {
  using scratch = mkdtempDisposableSync(join(tmpdir(), "python-dist-"));
  const directory = scratch.path;
  const [python, runtime] = readPythonJson(
    "import json, sys",
    "from importlib.metadata import version",
    "print(json.dumps([sys.executable, 'tree-sitter==' + version('tree-sitter')]))",
  );
  const archives = buildArchives(directory, python);
  run("uv", [
    "run",
    "--no-sync",
    "twine",
    "check",
    "--strict",
    ...Object.values(archives),
  ]);

  for (const [format, archive] of Object.entries(archives)) {
    await t.test(format, () => {
      const environment = join(directory, format);
      run("uv", ["venv", "--python", python, environment], directory);
      const executable = join(
        environment,
        process.platform === "win32" ? "Scripts/python.exe" : "bin/python",
      );
      run(
        "uv",
        ["pip", "install", "--python", executable, archive, runtime],
        directory,
      );
      checkInstallation(environment, executable);
    });
  }
});

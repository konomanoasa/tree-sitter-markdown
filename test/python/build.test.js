import assert from "node:assert/strict";
import {
  cpSync,
  existsSync,
  mkdtempSync,
  readdirSync,
  readFileSync,
  rmSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import npmPackage from "../../package.json" with { type: "json" };
import {
  assertLicenses,
  assertMetadata,
  configuration,
  execute,
  packageName,
  referencePlatform,
  root,
  run,
  unpackNpmArchive,
} from "../support/build.js";

const distributionName = npmPackage.name.replace(/^@([^/]+)\//, "$1-");
const policy = "PARSING_POLICY.md";
const hasPolicy = existsSync(join(root, policy));

test("Python distribution metadata matches the configured grammar", {
  skip: !referencePlatform,
}, () => {
  const project = JSON.parse(
    run("uv", [
      "run",
      "--no-sync",
      "python",
      "-c",
      "import json, tomllib; print(json.dumps(tomllib.load(open('pyproject.toml', 'rb'))['project']))",
    ]),
  );
  assert.equal(project.name, distributionName);
  assertMetadata(
    project.version,
    project.description,
    project.license,
    project.urls?.Repository,
  );
});

test("sdist, wheel and npm archives install the public Python binding in isolated environments", () => {
  const directory = mkdtempSync(join(tmpdir(), `${packageName}-python-`));
  try {
    const [python, runtime] = JSON.parse(
      run("uv", [
        "run",
        "--no-sync",
        "python",
        "-c",
        "import json, sys; from importlib.metadata import version; print(json.dumps([sys.executable, 'tree-sitter==' + version('tree-sitter')]))",
      ]),
    );
    const source = join(directory, "source");
    for (const path of [
      "LICENSE",
      ...(existsSync(join(root, "unicode")) ? ["LICENSE-UNICODE"] : []),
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
    ]) {
      cpSync(join(root, path), join(source, path), { recursive: true });
    }
    run("uv", [
      "build",
      "--no-sources",
      "--python",
      python,
      "--out-dir",
      directory,
      source,
    ]);
    const npmOutput = join(directory, "npm-wheel");
    run("uv", [
      "build",
      "--wheel",
      "--no-sources",
      "--python",
      python,
      "--out-dir",
      npmOutput,
      unpackNpmArchive(directory),
    ]);
    const archives = [
      [directory, ".tar.gz"],
      [directory, ".whl"],
      [npmOutput, ".whl"],
    ].map(([output, suffix]) => {
      const matches = readdirSync(output).filter((name) =>
        name.endsWith(suffix),
      );
      assert.equal(matches.length, 1, suffix);
      return join(output, matches[0]);
    });
    run("uv", ["run", "--no-sync", "twine", "check", "--strict", ...archives]);
    for (const [index, archive] of archives.entries()) {
      const environment = join(directory, `env-${index}`);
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
      if (hasPolicy) {
        assert.deepEqual(
          readFileSync(
            join(environment, "share", "doc", distributionName, policy),
          ),
          readFileSync(join(root, policy)),
        );
      }
      const result = execute(
        executable,
        ["-I", join(import.meta.dirname, "bindings.test.py")],
        directory,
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
        directory,
      );
      assertLicenses(licenses.trim());
    }
  } finally {
    rmSync(directory, { recursive: true, force: true });
  }
});

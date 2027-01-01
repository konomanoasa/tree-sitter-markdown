import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { existsSync, readdirSync, readFileSync } from "node:fs";
import { join } from "node:path";
import npmPackage from "../../package.json" with { type: "json" };
import { packageName, root } from "../../scripts/tree-sitter.js";

const buildTimeoutMs = 180_000;
const commandOutputBytes = 64 * 1024 * 1024;

export { packageName, root };
export const distributionName = npmPackage.name.replace(/^@([^/]+)\//, "$1-");
export const licenseFiles = existsSync(join(root, "unicode"))
  ? ["LICENSE", "LICENSE-UNICODE"]
  : ["LICENSE"];
export const configuration = JSON.parse(
  readFileSync(join(root, "tree-sitter.json"), "utf8"),
);
export const referencePlatform =
  !process.env.CI || process.platform === "linux";

export function assertMetadata(version, description, license, repository) {
  const metadata = configuration.metadata;
  assert.equal(version, metadata.version);
  assert.equal(description, metadata.description);
  assert.equal(license, metadata.license);
  assert.equal(repository, metadata.links.repository);
}

export function assertLicenses(directory) {
  for (const name of licenseFiles) {
    assert.deepEqual(
      readFileSync(join(directory, name)),
      readFileSync(join(root, name)),
      name,
    );
  }
}

export function findArchive(directory, suffix) {
  const matches = readdirSync(directory).filter((name) =>
    name.endsWith(suffix),
  );
  assert.equal(
    matches.length,
    1,
    `Expected one ${suffix} archive in ${directory}`,
  );
  return join(directory, matches[0]);
}

export function execute(
  command,
  args,
  cwd,
  expectedStatus,
  timeoutMs = buildTimeoutMs,
  extraEnv = {},
) {
  const env = Object.assign({ ...process.env }, extraEnv);
  delete env.NODE_TEST_CONTEXT;
  const result = spawnSync(command, args, {
    cwd,
    env,
    encoding: "utf8",
    timeout: timeoutMs,
    maxBuffer: commandOutputBytes,
    windowsHide: true,
    killSignal: "SIGKILL",
  });
  assert.ifError(result.error);
  assert.equal(result.status, expectedStatus, result.stdout + result.stderr);
  return result;
}

export function run(command, args, cwd = root, extraEnv = {}) {
  return execute(command, args, cwd, 0, buildTimeoutMs, extraEnv).stdout;
}

export function runNpm(args, cwd = root) {
  const npm = process.env.npm_execpath;
  assert.ok(npm, "Run distribution checks through npm.");
  return run(process.execPath, [npm, ...args], cwd);
}

export function packNpmArchive(directory) {
  const [archive] = Object.values(
    JSON.parse(
      runNpm([
        "pack",
        "--json",
        "--ignore-scripts",
        "--pack-destination",
        directory,
      ]),
    ),
  );
  for (const { path } of archive.files) {
    assert.doesNotMatch(
      path,
      /^(target|build|dist|node_modules|[.]git|[.]venv)[/]/,
    );
  }
  return archive;
}

export function unpackNpmArchive(directory) {
  run("tar", ["-xf", packNpmArchive(directory).filename], directory);
  const source = join(directory, "package");
  assertLicenses(source);
  return source;
}

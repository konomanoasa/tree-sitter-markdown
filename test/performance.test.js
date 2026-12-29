import assert from "node:assert/strict";
import { writeFileSync } from "node:fs";
import { join } from "node:path";
import { test } from "node:test";
import {
  buildParser,
  createTreeSitter,
  grammars,
} from "../scripts/tree-sitter.js";

const warmupSamples = 1;
const measurementSamples = 3;
const parseTimeoutMs = 60_000;
const maximumDurationMultiplier = 8;
const scalingSlackMs = 100;
const sizes = [128, 256, 512];
const workloads = [
  {
    languages: ["markdown"],
    unit: "- **item** and _emphasis_\n",
    focus: "~~~js\nlet x = 1\n~~~\n",
    local: ["1", "2"],
    structure: ["~~~", ""],
  },
];

function createTimer(runner, grammar) {
  const library = buildParser(runner);
  const path = join(runner.directory, "input");
  const command = [
    "parse",
    "--lib-path",
    library,
    "--lang-name",
    grammar.name,
    "--encoding",
    "utf8",
    "--quiet",
    "--time",
  ];
  return (operation, { source, edits = [], statuses = [0] }) => {
    writeFileSync(path, source);
    const args = [...command];
    if (edits.length)
      args.push(
        "--edits",
        ...edits.map(
          ({ byte, deleteBytes, insert }) => `${byte} ${deleteBytes} ${insert}`,
        ),
      );
    args.push("--", path);
    const timing = edits.length
      ? /\bEdit: +([0-9.]+) ms/
      : /\bParse: +([0-9.]+) ms/;
    const description = `${operation}, ${Buffer.byteLength(source)} bytes`;
    const samples = [];
    for (let run = 0; run < warmupSamples + measurementSamples; run++) {
      const result = runner.run(args, { timeout: parseTimeoutMs });
      assert.ifError(result.error);
      const output = `${description}\n${result.stdout}${result.stderr}`;
      assert.equal(result.signal, null, output);
      assert.ok(statuses.includes(result.status), output);
      const ms = Number(result.stdout.match(timing)?.[1]);
      assert.ok(Number.isFinite(ms) && ms >= 0, output);
      if (run >= warmupSamples) samples.push(ms);
    }
    return samples.sort((a, b) => a - b)[Math.floor(samples.length / 2)];
  };
}

function operations(
  size,
  { unit, prefix = "", focus, suffix = "", local, structure },
) {
  const side = unit.repeat(size / 2);
  const before = prefix + side;
  const after = side + suffix;
  const source = before + focus + after;
  function edit([remove, insert]) {
    const index = focus.indexOf(remove);
    assert.ok(index >= 0, remove);
    return {
      byte: Buffer.byteLength(before + focus.slice(0, index)),
      deleteBytes: Buffer.byteLength(remove),
      insert,
    };
  }

  const change = edit(structure);
  const [remove, insert] = structure;
  const changed = before + focus.replace(remove, () => insert) + after;
  const repair = {
    byte: change.byte,
    deleteBytes: Buffer.byteLength(insert),
    insert: remove,
  };
  return {
    fresh: { source },
    local: { source, edits: [edit(local)] },
    structure: { source, edits: [change], statuses: [0, 1] },
    repair: { source: changed, edits: [repair] },
  };
}

function measure(context, time, inputs) {
  const baseline = new Map();
  for (const input of inputs) {
    const bytes = Buffer.byteLength(input.fresh.source);
    const result = { bytes };
    for (const [operation, sample] of Object.entries(input)) {
      const ms = time(operation, sample);
      result[`${operation}Ms`] = ms;
      if (!baseline.has(operation)) baseline.set(operation, ms);
      const limit =
        baseline.get(operation) * maximumDurationMultiplier + scalingSlackMs;
      assert.ok(
        ms <= limit,
        `${operation}, ${bytes} bytes: ${ms}ms exceeds ${limit}ms`,
      );
    }
    context.diagnostic(JSON.stringify(result));
  }
}

for (const grammar of grammars) {
  test(`${grammar.name}: fresh parsing, local edits, structural changes and repairs as input grows`, (context) => {
    using runner = createTreeSitter();
    const time = createTimer(runner, grammar);
    const workload = workloads.find(({ languages }) =>
      languages.includes(grammar.name),
    );
    assert.ok(workload, grammar.name);
    measure(
      context,
      time,
      sizes.map((size) => operations(size, workload)),
    );
  });
}

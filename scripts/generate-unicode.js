import { readFileSync, writeFileSync } from "node:fs";

const output = new URL("../unicode/properties.json", import.meta.url);
const version = "7.0.0";
const sources = [
  `https://www.unicode.org/Public/${version}/ucd/UnicodeData.txt`,
];
const foldingVersion = "10.0.0";
const caseFolding = {
  version: foldingVersion,
  sources: [
    `https://www.unicode.org/Public/${foldingVersion}/ucd/CaseFolding.txt`,
  ],
  statuses: ["C", "F"],
};

async function readUcd(source, version) {
  const response = await fetch(source, { signal: AbortSignal.timeout(30_000) });
  if (!response.ok) throw new Error(`${source} returned ${response.status}`);
  const text = await response.text();
  const name = source.split("/").at(-1).slice(0, -4);
  if (name === "UnicodeData") {
    const rows = text.trimEnd().split("\n");
    if (
      !rows[0].startsWith("0000;<control>;") ||
      !rows.at(-1)?.startsWith("10FFFD;<Plane 16 Private Use, Last>;") ||
      rows.some((row) => row.split(";").length !== 15)
    )
      throw new Error(`Invalid or incomplete UCD data from ${source}`);
    return text;
  }
  const header = `# ${name}-${version}.txt`;
  if (!text.startsWith(header) || !/#\s*EOF$/.test(text.trimEnd()))
    throw new Error(`Invalid or incomplete UCD data from ${source}`);
  return text;
}

function append(ranges, first, last) {
  const previous = ranges.at(-1);
  if (previous && previous[1] + 1 === first) previous[1] = last;
  else ranges.push([first, last]);
}

const check = process.argv[2] === "--check";
if (process.argv.length !== (check ? 3 : 2))
  throw new Error("Usage: node scripts/generate-unicode.js [--check]");

const [unicodeData, folding] = await Promise.all([
  readUcd(sources[0], version),
  readUcd(caseFolding.sources[0], caseFolding.version),
]);
const properties = {
  Decimal_Number: [],
  Letter: [],
  Punctuation: [],
  Space_Separator: [],
};
let first;
for (const line of unicodeData.trimEnd().split("\n")) {
  const [value, name, category] = line.split(";");
  const code = Number.parseInt(value, 16);
  if (name.endsWith(", First>")) {
    first = code;
    continue;
  }
  const start = name.endsWith(", Last>") ? first : code;
  if (category === "Nd") append(properties.Decimal_Number, start, code);
  if (category.startsWith("L")) append(properties.Letter, start, code);
  if (category.startsWith("P")) append(properties.Punctuation, start, code);
  if (category === "Zs") append(properties.Space_Separator, start, code);
}
const mappings = [];
for (const line of folding.split("\n")) {
  const [value, status, mapped] = line.split("; ");
  if (!caseFolding.statuses.includes(status)) continue;
  mappings.push(
    [value, ...mapped.split(" ")].map((code) => Number.parseInt(code, 16)),
  );
}
if (!mappings.length) throw new Error("Missing case folding mappings");
const data = {
  version,
  sources,
  properties,
  caseFolding: { ...caseFolding, mappings },
};
const json = JSON.stringify(data, null, 2).replace(
  /\[\n +([0-9]+(?:,\n +[0-9]+)*|"[A-Z]"(?:,\n +"[A-Z]")*)\n +\]/g,
  (_, row) => `[${row.replaceAll(/,\n +/g, ", ")}]`,
);
const generated = `${json}\n`;
if (check) {
  if (readFileSync(output, "utf8") !== generated)
    throw new Error(
      "unicode/properties.json is stale. Run npm run generate:unicode.",
    );
} else writeFileSync(output, generated);

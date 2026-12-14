import { writeFileSync } from "node:fs";
import data from "../unicode/properties.json" with { type: "json" };

async function records(url) {
  const response = await fetch(url);
  if (!response.ok) throw new Error(`${url} returned ${response.status}`);
  return (await response.text()).trimEnd().split("\n");
}

function append(ranges, first, last) {
  const previous = ranges.at(-1);
  if (previous && previous[1] + 1 === first) previous[1] = last;
  else ranges.push([first, last]);
}

const properties = {
  Punctuation: [],
  Space_Separator: [],
  Letter: [],
  Decimal_Number: [],
};
let first;
for (const line of await records(data.sources[0])) {
  const [value, name, category] = line.split(";");
  const code = Number.parseInt(value, 16);
  if (name.endsWith(", First>")) {
    first = code;
    continue;
  }
  const start = name.endsWith(", Last>") ? first : code;
  if (category.startsWith("P")) append(properties.Punctuation, start, code);
  if (category === "Zs") append(properties.Space_Separator, start, code);
  if (category.startsWith("L")) append(properties.Letter, start, code);
  if (category === "Nd") append(properties.Decimal_Number, start, code);
}

const mappings = [];
for (const line of await records(data.caseFolding.sources[0])) {
  const [value, status, mapped] = line.split("; ");
  if (!data.caseFolding.statuses.includes(status)) continue;
  mappings.push(
    [value, ...mapped.split(" ")].map((code) => Number.parseInt(code, 16)),
  );
}

const output = {
  ...data,
  properties,
  caseFolding: { ...data.caseFolding, mappings },
};
const json = JSON.stringify(output, null, 2).replace(
  /\[\s*(\d+(?:,\s*\d+)+|"[A-Z]"(?:,\s*"[A-Z]")+)\s*\]/g,
  (_, row) => `[${row.replaceAll(/,\s*/g, ", ")}]`,
);
writeFileSync(
  new URL("../unicode/properties.json", import.meta.url),
  `${json}\n`,
);

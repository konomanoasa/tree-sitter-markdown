import data from "./properties.json" with { type: "json" };

export const punctuation = data.properties.Punctuation;
export const spaceSeparator = data.properties.Space_Separator;
export const domainAlphanumeric = [
  ...data.properties.Letter,
  ...data.properties.Decimal_Number,
].sort(([a], [b]) => a - b);
export const caseFolds = data.caseFolding.mappings;

export function rangeRows(ranges) {
  return ranges.map(
    ([lo, hi]) => `  {0x${lo.toString(16)}, 0x${hi.toString(16)}},`,
  );
}

export function tableRows(rows) {
  return rows.map((row) => `  {${row.join(", ")}},`);
}

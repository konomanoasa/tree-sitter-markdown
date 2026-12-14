export function tableRows(rows) {
  return rows.map((row) => `  {${row.join(", ")}},`);
}

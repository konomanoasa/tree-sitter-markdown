import assert from "node:assert/strict";
import { test } from "node:test";
import { createParser } from "./support/parser.js";

test("Markup delimiters occupy one anonymous leaf per character across a surrogate pair", () => {
  const parser = createParser();
  const source =
    "<!DOCTYPE html><?p?><html><svg><![CDATA[😀]]><g/></svg></html>";
  for (const prefix of ["", "text "]) {
    const root = parser.parse(prefix + source).rootNode;
    assert.equal(root.hasError, false, root.toString());
    for (const match of source.matchAll(/[<>!?/[\]]/g)) {
      const start = prefix.length + match.index;
      const leaf = root.descendantForIndex(start, start + 1);
      assert.deepEqual(
        [leaf.type, leaf.isNamed, leaf.startIndex, leaf.endIndex],
        [match[0], false, start, start + 1],
      );
    }
  }
});

test("Block and inline DOCTYPE leaves exclude whitespace between the name and identifiers", () => {
  const parser = createParser();
  const source = `<!DOCTYPE  html PuBliC ' a ' "b">`;
  for (const prefix of ["", "x "]) {
    const root = parser.parse(prefix + source).rootNode;
    assert.equal(root.hasError, false);
    const [doctype] = root.descendantsOfType("doctype");
    assert.equal(doctype.parent?.type, prefix ? "inline_html" : "html_block");
    assert.equal(doctype.childForFieldName("name")?.text, "html");
    assert.equal(doctype.childForFieldName("public_identifier")?.text, "' a '");
    assert.equal(doctype.childForFieldName("system_identifier")?.text, '"b"');
    const leaves = doctype.children.flatMap((node) =>
      node.childCount ? node.children : [node],
    );
    assert.deepEqual(
      leaves.map((node) => [
        node.type,
        node.startIndex - prefix.length,
        node.endIndex - prefix.length,
      ]),
      [
        ["<", 0, 1],
        ["!", 1, 2],
        ["doctype_keyword", 2, 9],
        ["doctype_name", 11, 15],
        ["doctype_keyword", 16, 22],
        ["'", 23, 24],
        ["doctype_identifier_text", 24, 27],
        ["'", 27, 28],
        ['"', 29, 30],
        ["doctype_identifier_text", 30, 31],
        ['"', 31, 32],
        [">", 32, 33],
      ],
    );
  }
});

test("A vertical tab is part of the DOCTYPE name or the text after its parts", () => {
  const parser = createParser();
  for (const { source, name, rest } of [
    { source: "<!DOCTYPE\va\vb c>", name: "\va\vb", rest: "c" },
    { source: '<!DOCTYPE a \vPUBLIC "b">', name: "a", rest: '\vPUBLIC "b"' },
    { source: '<!DOCTYPE a PUBLIC\v"b">', name: "a", rest: '\v"b"' },
    { source: '<!DOCTYPE a SYSTEM "b" \vc>', name: "a", rest: "\vc" },
  ]) {
    const root = parser.parse(source).rootNode;
    assert.equal(root.hasError, false);
    const leaves = root.descendantsOfType(["doctype_name", "declaration_text"]);
    assert.deepEqual(
      leaves.map((node) => node.text),
      [name, rest],
      source,
    );
  }
});

for (const [name, newline] of [
  ["LF", "\n"],
  ["CR", "\r"],
  ["CRLF", "\r\n"],
]) {
  test(`${name} stays in a single HTML leaf in blocks and inline markup`, () => {
    const parser = createParser();
    const body = `a${newline}b${newline}c`;
    for (const [open, close, type, content = ` ${body}`] of [
      ['<div k="', '">', "attribute_text"],
      ["<!--", "-->", "comment_text"],
      [`<?t ${newline}\t`, "?>", "processing_text", body],
      [`<!D ${newline}\t`, ">", "declaration_text", body],
      ['<!DOCTYPE html SYSTEM "', '">', "doctype_identifier_text"],
      ["<![CDATA[", "]]>", "cdata_text"],
    ]) {
      for (const prefix of ["", "x "]) {
        const source = prefix + open + content + close;
        const root = parser.parse(source).rootNode;
        assert.equal(root.hasError, false, source);
        const owner = prefix ? "inline_html" : "html_block";
        const [html] = root.descendantsOfType(owner);
        assert.ok(html, source);
        const start = prefix.length + open.length;
        assert.deepEqual(
          html
            .descendantsOfType(type)
            .map((node) => [
              node.startIndex - start,
              node.endIndex - start,
              node.text,
            ]),
          [[0, content.length, content]],
          source,
        );
      }
    }
  });

  test(`${name} next to a character reference stays in the quoted attribute text`, () => {
    const parser = createParser();
    for (const prefix of ["", "x "]) {
      const source = `${prefix}<div k='a${newline}&amp;${newline}b'>`;
      const root = parser.parse(source).rootNode;
      assert.equal(root.hasError, false);
      const [value] = root.descendantsOfType("attribute_value");
      assert.deepEqual(
        value.namedChildren.map((node) => [node.type, node.text]),
        [
          ["attribute_text", `a${newline}`],
          ["character_reference", "&amp;"],
          ["attribute_text", `${newline}b`],
        ],
      );
    }
  });

  test(`${name} after an equals sign belongs to the attribute only before a value`, () => {
    const parser = createParser();
    const gap = ` ${newline}`;
    for (const [source, expected] of [
      [`<div b=${gap}>`, "b="],
      [`<div b=${gap}x>`, `b=${gap}x`],
      [`a <i b=${gap}x>`, `b=${gap}x`],
    ]) {
      const root = parser.parse(source).rootNode;
      assert.equal(root.hasError, false);
      assert.deepEqual(
        root.descendantsOfType("attribute").map((node) => node.text),
        [expected],
      );
    }
  });

  test(`Spaces and tabs before ${name} still count toward a list item's blank line limit`, () => {
    const parser = createParser();
    for (const [item, gap] of [
      ["-", "  "],
      [`-\t${newline}  a`, `  ${newline}\t`],
    ]) {
      const source = `${item}${newline}${gap}${newline}  b`;
      const root = parser.parse(source).rootNode;
      assert.equal(root.hasError, false, source);
      assert.deepEqual(
        root.namedChildren.map((node) => [node.type, node.text]),
        [
          ["list", item],
          ["paragraph", "b"],
        ],
        source,
      );
    }
  });

  test(`${name} continues a footnote only after two trailing spaces`, () => {
    const body = `[^n]: a  ${newline}b`;
    const source = `${body} ${newline}c`;
    const root = createParser().parse(source).rootNode;
    assert.equal(root.hasError, false);
    assert.deepEqual(
      root.namedChildren.map((n) => [n.type, n.text]),
      [
        ["footnote_definition", body],
        ["paragraph", "c"],
      ],
    );
    assert.equal(
      root.descendantsOfType("hard_line_break")[0].text,
      `  ${newline}`,
    );
  });

  test(`${name} ends the hard break immediately before display math`, () => {
    const parser = createParser();
    for (const marker of ["\\", "  ", "   "]) {
      const line = `a${marker}${newline}`;
      const root = parser.parse(`${line}$$x$$`).rootNode;
      assert.equal(root.hasError, false);
      assert.deepEqual(
        root.namedChildren.map((node) => [node.type, node.text]),
        [
          ["paragraph", line],
          ["math_block", "$$x$$"],
        ],
      );
      assert.deepEqual(
        root.namedChildren[0].namedChildren.map((node) => [
          node.type,
          node.text,
        ]),
        [
          ["text", "a"],
          ["hard_line_break", marker + newline],
        ],
      );
    }
  });

  test(`${name} preserves both sides of a blank line and the final newline`, () => {
    const source = `猫\t🐾${newline}${newline}z${newline}`;
    const root = createParser().parse(source).rootNode;
    assert.equal(root.hasError, false);
    assert.equal(root.endIndex, source.length);
    assert.deepEqual(
      root.descendantsOfType("text").map((n) => n.text),
      ["猫\t🐾", "z"],
    );
  });
}

test("Only a hard break directly before display math extends the paragraph", () => {
  const parser = createParser();
  for (const [source, expected] of [
    ["a \n$$x$$", "a"],
    ["a \t\n$$x$$", "a"],
    ["a\\ \n$$x$$", "a\\"],
    ["a\\\\\n$$x$$", "a\\\\"],
    ["a\\\n\n$$x$$", "a\\"],
    ["a\\\n# h", "a\\"],
    ["a\\\n```math\nx\n```", "a\\"],
  ]) {
    const root = parser.parse(source).rootNode;
    assert.equal(root.hasError, false, source);
    const [paragraph] = root.namedChildren;
    assert.equal(paragraph.type, "paragraph", source);
    assert.equal(paragraph.text, expected, source);
  }
});

test("Quote markers separate comment text after the line ending", () => {
  const parser = createParser();
  for (const prefix of ["", "x "]) {
    const root = parser.parse(`> ${prefix}<!--a\n> b-->`).rootNode;
    assert.equal(root.hasError, false);
    const [comment] = root.descendantsOfType("comment");
    assert.deepEqual(
      comment.namedChildren.map((node) => [node.type, node.text]),
      [
        ["comment_text", "a\n"],
        ["block_quote_marker", ">"],
        ["comment_text", "b"],
      ],
    );
  }
});

test("Only indentation removed by Markdown splits an HTML body", () => {
  const parser = createParser();
  for (const [source, ...expected] of [
    ["<!--a\n  b-->", "a\n  b"],
    ["x <!--a\n  b-->", "a\n", "b"],
    ["- <!--a\n    b-->", "a\n", "  b"],
    ["- x <!--a\n    b-->", "a\n", "b"],
  ]) {
    const root = parser.parse(source).rootNode;
    assert.equal(root.hasError, false, source);
    assert.deepEqual(
      root.descendantsOfType("comment_text").map((node) => node.text),
      expected,
      source,
    );
  }
});

for (const type of ["NOTE", "TIP", "IMPORTANT", "WARNING", "CAUTION"]) {
  test(`${type} preserves its spelling before trailing spaces and a quoted list`, () => {
    const source = `> [!${type}] \t\n> - item`;
    const root = createParser().parse(source).rootNode;
    assert.equal(root.hasError, false);
    const [alert] = root.namedChildren;
    assert.equal(alert.type, "alert");
    assert.equal(alert.childForFieldName("type")?.text, type);
    assert.equal(alert.lastNamedChild?.type, "list");
  });
}

test("Bare destinations and URI autolinks exclude DEL but accept its neighbors", () => {
  const source =
    "[a](u~) [a](u\u007f) [a](u\u0080) [a](<u\u007f>)\n" +
    "<ab:c~> <ab:c\u007f> <ab:c\u0080> <ab:c\u001f>";
  const root = createParser().parse(source).rootNode;
  assert.equal(root.hasError, false);
  assert.deepEqual(
    root.descendantsOfType("link").map((n) => n.text),
    ["[a](u~)", "[a](u\u0080)", "[a](<u\u007f>)"],
  );
  assert.deepEqual(
    root.descendantsOfType("autolink").map((n) => n.text),
    ["<ab:c~>", "<ab:c\u0080>"],
  );
});

test("Spaces and tabs at the end of a line belong to no text", () => {
  const root = createParser().parse("a\t\nb \t\n# c\t").rootNode;
  assert.equal(root.hasError, false);
  assert.deepEqual(
    root.descendantsOfType("text").map((n) => n.text),
    ["a", "b", "c"],
  );
});

for (const { source, cells } of [
  {
    source: "> a\n  b|c\n> -|-",
    cells: [
      [6, "b"],
      [8, "c"],
    ],
  },
  {
    source: "> a\n  |b|c|\n> -|-",
    cells: [
      [7, "b"],
      [9, "c"],
    ],
  },
]) {
  test(`A table header on the lazy line of ${JSON.stringify(source)} starts after its indentation`, () => {
    const root = createParser().parse(source).rootNode;
    assert.equal(root.hasError, false);
    const [table] = root.descendantsOfType("table");
    assert.equal(table.startIndex, 6);
    assert.deepEqual(
      root.descendantsOfType("table_cell").map((n) => [n.startIndex, n.text]),
      cells,
    );
  });
}

for (const [type, block] of [
  ["paragraph", "a  \nb"],
  ["atx_heading", "# a"],
  ["atx_heading", "# a ##"],
  ["setext_heading", "a\n==="],
  ["thematic_break", "- - -"],
  ["link_reference_definition", "[a]: /u"],
  ["footnote_definition", "[^n]: a"],
  ["math_block", "$$x$$"],
  ["math_block", "$$\na\n\nb\n$$"],
  ["table", "a|b\n-|-\nc|d"],
  ["table", "a|b\n-|-\nc|d|"],
  ["fenced_code_block", "~~~\na \t\n~~~"],
  ["html_block", "<div b="],
  ["block_quote", "> a\n>"],
  ["list", "-"],
  ["list", "- a\n\n- [x] b"],
]) {
  test(`${type} ends at the last character of ${JSON.stringify(block)}`, () => {
    const parser = createParser();
    for (const suffix of [" \t", " \t\r\n \t\r\nnext"]) {
      const source = block + suffix;
      const root = parser.parse(source).rootNode;
      assert.equal(root.hasError, false, source);
      assert.equal(root.endIndex, source.length, source);
      const [first] = root.namedChildren;
      assert.equal(first.type, type, source);
      assert.equal(first.text, block, source);
    }
  });
}

for (const [type, block] of [
  ["indented_code_block", "    a \t"],
  ["fenced_code_block", "~~~\n> a \t"],
  ["html_block", "<div> \t"],
]) {
  test(`${type} retains trailing spaces and tabs in its body`, () => {
    const root = createParser().parse(`> ${block}\n`).rootNode;
    assert.equal(root.hasError, false);
    const [quote] = root.namedChildren;
    const [, body] = quote.namedChildren;
    assert.equal(body.type, type);
    assert.equal(body.text, block);
    assert.equal(quote.text, `> ${block}`);
  });
}

for (const { name, source, type, block } of [
  {
    name: "Spaces after the keyword of an unclosed declaration",
    source: "<!A \t",
    type: "html_block",
    block: "<!A",
  },
  {
    name: "A form feed after the name of an unclosed document type",
    source: "<!DOCTYPE a\f",
    type: "html_block",
    block: "<!DOCTYPE a",
  },
  {
    name: "Indentation after the last line break of an unclosed comment",
    source: "- <!--\n ",
    type: "html_block",
    block: "<!--\n",
  },
  {
    name: "Indentation after the last blank line of an unclosed element",
    source: "- <pre>\n\n \nb",
    type: "html_block",
    block: "<pre>\n\n",
  },
  {
    name: "The space after the last quote marker of unclosed literal HTML",
    source: "> <pre>\n> ",
    type: "html_block",
    block: "<pre>\n>",
  },
  {
    name: "Indentation after the last line break of unclosed fenced code",
    source: "- ~~~\n ",
    type: "fenced_code_block",
    block: "~~~\n",
  },
]) {
  test(`${name} stays outside the block`, () => {
    const root = createParser().parse(source).rootNode;
    assert.equal(root.hasError, false);
    assert.deepEqual(
      root.descendantsOfType(type).map((node) => node.text),
      [block],
    );
  });
}

test("A name without preceding whitespace ends the start tag of an HTML block", () => {
  const parser = createParser();
  for (const { source, tag, rest } of [
    { source: '<div a="b"c>', tag: '<div a="b"', rest: "c>" },
    { source: "<p>\n<svg:rect x>", tag: "<svg", rest: ":rect x>" },
  ]) {
    const root = parser.parse(source).rootNode;
    assert.equal(root.hasError, false);
    assert.equal(root.descendantsOfType("start_tag").at(-1)?.text, tag);
    assert.deepEqual(
      root.descendantsOfType("html_text").map((node) => node.text),
      [rest],
    );
  }
});

test("An opening quote makes trailing spaces and tabs part of the attribute value", () => {
  const root = createParser().parse('<div b= \t>\n<div b="x \t').rootNode;
  assert.equal(root.hasError, false);
  assert.deepEqual(
    root.descendantsOfType("attribute").map((node) => node.text),
    ["b=", 'b="x \t'],
  );
});

for (const [name, space] of [
  ["vertical tab", "\v"],
  ["form feed", "\f"],
]) {
  for (const [owner, source, type] of [
    ["a checkbox", `- [x]${space}a`, "task_checked"],
    ["an opening task bracket", `- [${space}] a`, "task_unchecked"],
    ["the parenthesis of a link", `[a](${space}u)`, "link_destination"],
    ["the name of a tag", `x <a${space}b>`, "inline_html"],
  ]) {
    test(`A ${name} may follow ${owner}`, () => {
      const root = createParser().parse(source).rootNode;
      assert.equal(root.hasError, false);
      assert.equal(root.descendantsOfType(type).length, 1);
    });
  }

  test(`A ${name} inside a lone dollar or a footnote label leaves text`, () => {
    const parser = createParser();
    for (const source of [
      `$${space}a$`,
      `$a${space}$`,
      `[^a${space}b]\n\n[^a${space}b]: c`,
    ]) {
      const root = parser.parse(source).rootNode;
      assert.equal(root.hasError, false);
      const types = ["inline_math", "footnote_reference"];
      assert.deepEqual(root.descendantsOfType(types), [], source);
    }
  });

  test(`A ${name} is trimmed only at the edges of paragraph and Setext content`, () => {
    const parser = createParser();
    const body = `a${space}b${space}\n${space}c`;
    for (const [type, suffix] of [
      ["paragraph", ""],
      ["setext_heading", "\n==="],
    ]) {
      const source = `${space} ${body} ${space}${suffix}\n# next`;
      const root = parser.parse(source).rootNode;
      assert.equal(root.hasError, false);
      const [block, next] = root.namedChildren;
      assert.equal(block.type, type);
      assert.equal(block.startIndex, 2);
      assert.equal(next.type, "atx_heading");
      assert.deepEqual(
        block.descendantsOfType("text").map((node) => node.text),
        [`a${space}b${space}`, `${space}c`],
      );
    }
  });

  test(`Quote markers after a ${name} line belong to the container of the paragraph`, () => {
    const parser = createParser();
    const marker = "block_quote_marker";
    for (const { source, children } of [
      {
        source: `> ${space}\n> a`,
        children: [marker, marker, "paragraph"],
      },
      {
        source: `> > ${space}\n> > a`,
        children: [marker, marker, marker, "paragraph"],
      },
      {
        source: `> - ${space}\n>   a`,
        children: ["list_marker", marker, "paragraph"],
      },
      {
        source: `> - ${space}\n>   [ ] a`,
        children: ["list_marker", marker, "task_unchecked", "paragraph"],
      },
      {
        source: `> [b]: /u\n> ${space}\n> a`,
        children: [
          marker,
          "link_reference_definition",
          marker,
          marker,
          "paragraph",
        ],
      },
    ]) {
      const root = parser.parse(source).rootNode;
      assert.equal(root.hasError, false, source);
      const [paragraph] = root.descendantsOfType("paragraph");
      assert.equal(paragraph.text, "a", source);
      assert.deepEqual(
        paragraph.parent?.namedChildren.map((node) => node.type),
        children,
        source,
      );
    }
  });

  test(`A ${name} on a line by itself prevents a Setext heading without separating paragraphs`, () => {
    const source = `a\n${space}\nb\n===\n\nc\n${space}\n---`;
    const root = createParser().parse(source).rootNode;
    assert.equal(root.hasError, false);
    assert.deepEqual(
      root.namedChildren.map((node) => [node.type, node.text]),
      [
        ["paragraph", `a\n${space}\nb\n===`],
        ["paragraph", "c"],
        ["thematic_break", "---"],
      ],
    );
  });

  test(`A definition with a ${name} on a line by itself goes on over an underline`, () => {
    const parser = createParser();
    for (const source of [
      `[a\n${space}\n===\nb]: /u`,
      `[a]: /u "b\n${space}\n-\nc"`,
    ]) {
      const root = parser.parse(source).rootNode;
      assert.equal(root.hasError, false);
      assert.deepEqual(
        root.namedChildren.map((node) => [node.type, node.text]),
        [["link_reference_definition", source]],
      );
    }
  });

  test(`A ${name} is trimmed from fence info but remains in code`, () => {
    const source = `~~~${space} js${space}x ${space}\n${space}a${space}\n~~~\n~~~${space}\n~~~`;
    const root = createParser().parse(source).rootNode;
    assert.equal(root.hasError, false);
    assert.deepEqual(
      root
        .descendantsOfType(["info_string", "code_text"])
        .map((node) => node.text),
      [`js${space}x`, `${space}a${space}`],
    );
  });

  test(`A ${name} after a complete tag permits a type 7 HTML block`, () => {
    const source = `<a>${space}\nb\n\nx\n</a>${space}\ny`;
    const root = createParser().parse(source).rootNode;
    assert.equal(root.hasError, false);
    assert.deepEqual(
      root.namedChildren.map((node) => [node.type, node.text]),
      [
        ["html_block", `<a>${space}\nb`],
        ["paragraph", `x\n</a>${space}\ny`],
      ],
    );
    assert.deepEqual(
      root.descendantsOfType("html_text").map((node) => node.text),
      [space, "b"],
    );
  });

  test(`A ${name} counts as cell content on either side of a pipe`, () => {
    const source = `| ${space}a${space} |${space}\n|-|-|\n|${space}\n|b| ${space} |`;
    const root = createParser().parse(source).rootNode;
    assert.equal(root.hasError, false);
    assert.deepEqual(
      root.descendantsOfType("table_cell").map((node) => node.text),
      [`${space}a${space}`, space, space, "b", space],
    );
  });

  test(`A ${name} cannot pad a table delimiter`, () => {
    const parser = createParser();
    for (const source of [`a\n-${space}`, `a|b\n-|${space}-`]) {
      const root = parser.parse(source).rootNode;
      assert.equal(root.hasError, false);
      assert.deepEqual(
        root.namedChildren.map((node) => node.type),
        ["paragraph"],
      );
    }
  });

  test(`A ${name} separates definition fields and is excluded at the end of a definition`, () => {
    const single = `[a]:${space}/u${space}"t"`;
    const split = `[b]:${space}\n> ${space}/v${space}\n> ${space}'s'`;
    const source = `> ${single}${space}\n> ${split}${space}\n> [c]: /w${space}\n    [a] [b] [c]`;
    const root = createParser().parse(source).rootNode;
    assert.equal(root.hasError, false);
    const definitions = root.descendantsOfType("link_reference_definition");
    assert.deepEqual(
      definitions.map((node) => [
        node.text,
        node.childForFieldName("destination")?.text,
        node.childForFieldName("title")?.text,
      ]),
      [
        [single, "/u", "t"],
        [split, "/v", "s"],
        ["[c]: /w", "/w", undefined],
      ],
    );
    const [quote] = root.namedChildren;
    assert.equal(quote.type, "block_quote");
    assert.deepEqual(
      quote.descendantsOfType("link").map((node) => node.text),
      ["[a]", "[b]", "[c]"],
    );
  });

  test(`A ${name} on its own line after a definition starts a paragraph`, () => {
    const source = `[a]: /u${space}\n${space}\n# b`;
    const root = createParser().parse(source).rootNode;
    assert.equal(root.hasError, false);
    assert.deepEqual(
      root.namedChildren.map((node) => [node.type, node.text]),
      [
        ["link_reference_definition", "[a]: /u"],
        ["paragraph", space],
        ["atx_heading", "# b"],
      ],
    );
    assert.equal(root.namedChildren[1].childCount, 0);
  });
}

test("Only non-whitespace content on the first line starts a footnote body", () => {
  const source = "[^a]: \v\f\n\n[^b]: \fbody\v\n\n[^a] [^b]";
  const root = createParser().parse(source).rootNode;
  assert.equal(root.hasError, false);
  assert.deepEqual(
    root
      .descendantsOfType(["footnote_definition", "footnote_reference"])
      .map((node) => node.text),
    ["[^b]: \fbody", "[^b]"],
  );
  assert.equal(
    root.descendantsOfType("footnote_definition")[0].lastNamedChild?.text,
    "body",
  );
});

test("reference labels, destinations and titles separate escaped punctuation", () => {
  const root = createParser().parse('[a\\]b]: a\\)b "a\\"b"\n').rootNode;
  assert.equal(root.hasError, false);
  const [definition] = root.descendantsOfType("link_reference_definition");
  assert.deepEqual(
    definition.childrenForFieldName("label").map((n) => n.text),
    ["a", "\\]", "b"],
  );
  assert.deepEqual(
    definition.childForFieldName("destination")?.children.map((n) => n.text),
    ["a", "\\)", "b"],
  );
  assert.deepEqual(
    definition.childrenForFieldName("title").map((n) => n.text),
    ["a", '\\"', "b"],
  );
});

test("A checkbox can follow leading whitespace only within the first paragraph", () => {
  const parser = createParser();
  for (const { source, type, paragraphs } of [
    { source: "- \v[ ] a", type: "task_list_item", paragraphs: ["a"] },
    { source: "- \v\n  [ ] a", type: "task_list_item", paragraphs: ["a"] },
    { source: "- \f\n  [x] a", type: "task_list_item", paragraphs: ["a"] },
    { source: "- [ ] ", type: "task_list_item", paragraphs: [] },
    { source: "- [ ] \v", type: "task_list_item", paragraphs: ["\v"] },
    { source: "- [ ]\v", type: "task_list_item", paragraphs: ["\v"] },
    { source: "- xx] a", type: "list_item", paragraphs: ["xx] a"] },
    { source: "- [x]\n  \f ", type: "task_list_item", paragraphs: ["\f"] },
    {
      source: "- \v\r\n  \f\r\n  [x] a\r\n  ===",
      type: "task_list_item",
      paragraphs: ["a\r\n  ==="],
    },
    {
      source: "- \v\n\n  [ ] a",
      type: "list_item",
      paragraphs: ["\v", "[ ] a"],
    },
    {
      source: "- a\n  \f\n  [x] b",
      type: "list_item",
      paragraphs: ["a\n  \f\n  [x] b"],
    },
  ]) {
    const root = parser.parse(source).rootNode;
    assert.equal(root.hasError, false, source);
    const [list] = root.namedChildren;
    assert.equal(list.firstNamedChild?.type, type, source);
    assert.deepEqual(
      list.descendantsOfType("paragraph").map((node) => node.text),
      paragraphs,
      source,
    );
  }
});

test("A checkbox accepts one line ending character regardless of continuation indentation", () => {
  const parser = createParser();
  for (const { source, expected } of [
    { source: "- [\n] a", expected: ["\n"] },
    { source: "- [\n  ] a", expected: ["\n"] },
    { source: "- - [\r\t] a", expected: ["\r"] },
    { source: "> - [\r ] a", expected: ["\r"] },
    { source: "- [\r\n] a", expected: [] },
    { source: "> - [\r\n>   ] a", expected: [] },
    { source: "- [\n\n  ] a", expected: [] },
    { source: "- [\n  \v] a", expected: [] },
    { source: "- [\n  ]a", expected: [] },
  ]) {
    const root = parser.parse(source).rootNode;
    assert.equal(root.hasError, false, source);
    assert.deepEqual(
      root.descendantsOfType("task_unchecked").map((node) => node.text),
      expected,
      source,
    );
  }
});

test("Literal brackets leave the URL and following inline syntax unchanged", () => {
  const parser = createParser();
  for (const uri of [
    "www.a.b~x~(",
    "http://b.c[d](u)",
    "https://a.b/`x`z",
    "www.a.b/*x*/",
  ]) {
    for (const prefix of ["x (", "[ (", "[a ", "[ [a "]) {
      const source = `${prefix}${uri} [b](v)`;
      const root = parser.parse(source).rootNode;
      assert.equal(root.hasError, false, source);
      assert.deepEqual(
        root.firstNamedChild?.namedChildren.map((node) => [
          node.type,
          node.text,
        ]),
        [
          ["text", prefix],
          ["extended_autolink", uri],
          ["text", " "],
          ["link", "[b](v)"],
        ],
        source,
      );
    }
  }
});

test("An address elsewhere in the paragraph does not change how a URL start is judged", () => {
  const parser = createParser();
  const uris = (source) =>
    parser
      .parse(source)
      .rootNode.descendantsOfType("uri")
      .map((node) => node.text);
  for (const source of [
    "x&#32;http://a.b",
    "[x&#32;http://a.b]",
    "~x www.a.b.~!A",
  ]) {
    assert.deepEqual(uris(`a@b.c ${source}`), uris(source), source);
    assert.deepEqual(
      uris(`[x http://c.d] ${source}`),
      ["http://c.d]", ...uris(source)],
      source,
    );
  }
});

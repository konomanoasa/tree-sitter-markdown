const delimited = ($, open, close, delimiter) =>
  seq(alias(open, delimiter), repeat1($._inline), alias(close, delimiter));

const line = ($, leaf) =>
  seq($._code_line, $._line_prefix, choice(leaf, $._end));

const separated = ($, block) => prec.right(seq(block, repeat($._blank)));

const part = ($, name, leaf) => choice(field(name, leaf), $._split);

const math = ($, body) =>
  seq(
    field("opening", alias($._math_open, $.math_delimiter)),
    body,
    field("closing", alias($._math_close, $.math_delimiter)),
  );

const valuePart = ($, leaf) =>
  choice(leaf, $.backslash_escape, $.character_reference);

const pieces = ($, piece) => seq(piece, repeat(choice(piece, $._more)));

const value = ($, leaf) => pieces($, valuePart($, leaf));

const address = ($, kind, leaf) =>
  seq(
    valuePart($, leaf),
    kind,
    repeat(choice(valuePart($, leaf), $._more)),
    $._end,
  );

const label = ($, leaf) => {
  const piece = valuePart($, leaf);
  return seq(field("label", piece), repeat(part($, "label", piece)));
};

const htmlText = ($, text) =>
  repeat(choice(text, $.backslash_escape, $._html_gap));

const htmlBody = ($, text, ...closing) =>
  seq(htmlText($, text), choice(seq(...closing), $._html_stop));

const quotedHtml = ($, text) =>
  choice(
    ...[alias($._double_quote, '"'), alias($._single_quote, "'")].map((quote) =>
      seq(quote, htmlText($, text), optional(quote)),
    ),
  );

const title = ($, open, opening, close = open, closing = opening) =>
  seq(
    alias(open, opening),
    repeat(part($, "title", valuePart($, $.link_title))),
    alias(close, closing),
  );

export default grammar({
  name: "markdown",
  extras: ($) => [$._unmatchable],
  externals: ($) => [
    $._blank,
    $._quote,
    $._alert,
    $.alert_type,
    $._close_quote,
    $._continued_quote,
    $.block_quote_marker,
    $._list,
    $._item,
    $._task,
    $.list_number,
    $.list_marker,
    $.task_checked,
    $.task_unchecked,
    $._close_item,
    $._close_list,
    $._atx,
    $.atx_marker,
    $._fence,
    $._display,
    $._math_open,
    $.math_text,
    $._math_close,
    $.code_fence,
    $.info_string_text,
    $._code_line,
    $._closing,
    $._newline,
    $._html,
    $.html_text,
    $._html_gap_space,
    $._html_stop,
    $._slash,
    $._question,
    $.tag_name,
    $.attribute_name,
    $._attribute_name_before_equals,
    $._equals,
    $._equals_without_value,
    $.attribute_text,
    $._comment_open,
    $.comment_text,
    $._comment_close,
    $.processing_target,
    $.processing_text,
    $.declaration_keyword,
    $.declaration_text,
    $.doctype_keyword,
    $.doctype_name,
    $._doctype_public,
    $._doctype_system,
    $.doctype_identifier_text,
    $.cdata_keyword,
    $.cdata_text,
    $._table,
    $._delimiters,
    $._row,
    $._cell,
    $._pipe,
    $.table_delimiter,
    $._paragraph,
    $._setext,
    $.setext_underline,
    $._break,
    $._break_marker,
    $._indented,
    $.code_text,
    $._definition,
    $._footnote,
    $._note_open,
    $._caret,
    $.footnote_label,
    $._open_label,
    $._close_label,
    $.link_label,
    $._colon,
    $.destination_text,
    $.text,
    $.soft_line_break,
    $.hard_line_break,
    $.backslash_escape,
    $._character_reference,
    $._decimal_reference,
    $._lower_hex_reference,
    $._upper_hex_reference,
    $.reference_name,
    $.reference_digits,
    $._semicolon,
    $._lt,
    $._gt,
    $._uri,
    $.uri_text,
    $._email_address,
    $._address_text,
    $._span_open,
    $._span_close,
    $._strong_open,
    $._strong_close,
    $._strike_open,
    $._strike_close,
    $._em_open,
    $._em_close,
    $._bang,
    $._image_open,
    $._target_open,
    $._target_close,
    $._double_quote,
    $._single_quote,
    $._title_open,
    $._title_close,
    $.link_title,
    $._link_open,
    $._link_close,
    $._more,
    $._end,
    $._invalid,
  ],
  rules: {
    document: ($) => repeat($._block),
    _unmatchable: () => token(seq(/[\s\S]/, /[^\s\S]/)),
    _block: ($) => choice($._blank, $._quote_line, separated($, $._content)),
    _content: ($) =>
      choice(
        $.atx_heading,
        $.list,
        $.table,
        $.fenced_code_block,
        $.math_block,
        $.html_block,
        $.paragraph,
        $.setext_heading,
        $.block_quote,
        $.alert,
        $.thematic_break,
        $.indented_code_block,
        $.link_reference_definition,
        $.footnote_definition,
      ),
    block_quote: ($) =>
      seq($._quote, $.block_quote_marker, repeat($._block), $._close_quote),
    alert: ($) =>
      seq(
        $._alert,
        $.block_quote_marker,
        alias($._open_label, "["),
        alias($._bang, "!"),
        field("type", $.alert_type),
        alias($._close_label, "]"),
        repeat($._block),
        $._close_quote,
      ),
    _quote_line: ($) =>
      separated($, seq($._continued_quote, $.block_quote_marker)),
    atx_heading: ($) =>
      seq(
        $._atx,
        field("opening", $.atx_marker),
        repeat($._inline),
        optional(field("closing", $.atx_marker)),
        $._end,
      ),
    list: ($) =>
      seq(
        $._list_entry,
        repeat(seq(repeat(choice($._blank, $._quote_line)), $._list_entry)),
        $._close_list,
      ),
    _list_entry: ($) => separated($, choice($.list_item, $.task_list_item)),
    _item_start: ($) =>
      seq(
        choice($._list, $._item),
        optional($.list_number),
        $.list_marker,
        repeat(choice($._blank, $._quote_line)),
      ),
    list_item: ($) =>
      seq(
        $._item_start,
        optional(seq($._content, repeat($._block))),
        $._close_item,
      ),
    task_list_item: ($) =>
      seq(
        $._item_start,
        $._task,
        alias($._open_label, "["),
        choice(
          $.task_checked,
          seq($.task_unchecked, repeat($.block_quote_marker)),
        ),
        alias($._close_label, "]"),
        repeat($._block),
        $._close_item,
      ),
    table: ($) =>
      seq(
        $.table_header,
        $._delimiters,
        $._line_prefix,
        $.table_delimiter_row,
        repeat($._table_line),
        $._end,
      ),
    table_header: ($) => seq($._table, repeat1($._table_part)),
    _table_part: ($) => choice(alias($._pipe, "|"), $.table_cell),
    table_cell: ($) => seq($._cell, repeat($._inline), $._end),
    table_delimiter_row: ($) => {
      const pipe = alias($._pipe, "|");
      const separator = seq(pipe, optional($._more));
      return seq(
        optional(separator),
        $.table_alignment,
        repeat(seq(separator, $.table_alignment)),
        optional(pipe),
      );
    },
    table_alignment: ($) =>
      seq(
        optional(alias($._colon, ":")),
        $.table_delimiter,
        optional(alias($._colon, ":")),
      ),
    _table_line: ($) => seq($._row, $._line_prefix, $.table_row),
    table_row: ($) => seq(repeat1($._table_part), $._end),
    _line_prefix: ($) => seq($._newline, repeat($.block_quote_marker)),
    _code_continuation: ($) => line($, $.code_text),
    fenced_code_block: ($) =>
      seq(
        $._fence,
        field("opening", $.code_fence),
        optional($.info_string),
        repeat($._code_continuation),
        choice(
          $._end,
          seq($._closing, $._line_prefix, field("closing", $.code_fence)),
        ),
      ),
    info_string: ($) => value($, $.info_string_text),
    math_block: ($) =>
      seq(
        $._display,
        math(
          $,
          choice(
            $.math_text,
            seq(repeat1(line($, $.math_text)), $._closing, $._line_prefix),
          ),
        ),
      ),
    html_block: ($) =>
      seq(
        $._html,
        repeat1(
          choice(
            $._html_markup,
            $.html_text,
            $.character_reference,
            $._html_gap,
          ),
        ),
        $._end,
      ),
    inline_html: ($) => $._html_markup,
    _html_markup: ($) =>
      choice(
        $.start_tag,
        $.end_tag,
        $.comment,
        $.processing_instruction,
        $.declaration,
        $.doctype,
        $.cdata_section,
      ),
    _html_gap: ($) => choice($._split, $._html_gap_space),
    start_tag: ($) =>
      seq(
        alias($._lt, "<"),
        field("name", $.tag_name),
        repeat(choice($.attribute, $._html_gap)),
        choice(
          seq(optional(alias($._slash, "/")), alias($._gt, ">")),
          $._html_stop,
        ),
      ),
    end_tag: ($) =>
      seq(
        alias($._lt, "<"),
        alias($._slash, "/"),
        field("name", $.tag_name),
        repeat($._html_gap),
        choice(alias($._gt, ">"), $._html_stop),
      ),
    attribute: ($) =>
      choice(
        field("name", $.attribute_name),
        seq(
          field(
            "name",
            alias($._attribute_name_before_equals, $.attribute_name),
          ),
          repeat($._html_gap),
          choice(
            alias($._equals_without_value, "="),
            seq(
              alias($._equals, "="),
              repeat($._html_gap),
              field("value", $.attribute_value),
            ),
          ),
        ),
      ),
    attribute_value: ($) =>
      prec.right(
        choice(
          quotedHtml($, choice($.attribute_text, $.character_reference)),
          value($, $.attribute_text),
        ),
      ),
    comment: ($) =>
      seq(
        alias($._comment_open, "<!--"),
        htmlBody($, $.comment_text, alias($._comment_close, "-->")),
      ),
    processing_instruction: ($) =>
      seq(
        alias($._lt, "<"),
        alias($._question, "?"),
        optional($.processing_target),
        htmlBody(
          $,
          $.processing_text,
          alias($._question, "?"),
          alias($._gt, ">"),
        ),
      ),
    declaration: ($) =>
      seq(
        alias($._lt, "<"),
        alias($._bang, "!"),
        $.declaration_keyword,
        htmlBody($, $.declaration_text, alias($._gt, ">")),
      ),
    doctype: ($) =>
      seq(
        alias($._lt, "<"),
        alias($._bang, "!"),
        $.doctype_keyword,
        repeat($._html_gap),
        optional($._doctype_body),
        choice(alias($._gt, ">"), $._html_stop),
      ),
    _doctype_body: ($) =>
      seq(
        $._doctype_name,
        repeat($._html_gap),
        optional($._doctype_external),
        repeat(
          seq(
            choice($.declaration_text, $.backslash_escape),
            repeat($._html_gap),
          ),
        ),
      ),
    _doctype_name: ($) =>
      prec.right(
        pieces($, field("name", choice($.doctype_name, $.backslash_escape))),
      ),
    _doctype_external: ($) =>
      choice(
        seq(
          alias($._doctype_system, $.doctype_keyword),
          repeat($._html_gap),
          optional($._system_identifier),
        ),
        seq(
          alias($._doctype_public, $.doctype_keyword),
          repeat($._html_gap),
          optional(seq($._public_identifier, optional($._system_identifier))),
        ),
      ),
    _public_identifier: ($) =>
      seq(
        field("public_identifier", $.doctype_identifier),
        repeat($._html_gap),
      ),
    _system_identifier: ($) =>
      seq(
        field("system_identifier", $.doctype_identifier),
        repeat($._html_gap),
      ),
    doctype_identifier: ($) =>
      prec.right(quotedHtml($, $.doctype_identifier_text)),
    cdata_section: ($) =>
      seq(
        alias($._lt, "<"),
        alias($._bang, "!"),
        alias($._open_label, "["),
        $.cdata_keyword,
        alias($._open_label, "["),
        htmlBody(
          $,
          $.cdata_text,
          alias($._close_label, "]"),
          alias($._close_label, "]"),
          alias($._gt, ">"),
        ),
      ),
    thematic_break: ($) => seq($._break, $._break_marker),
    paragraph: ($) => seq($._paragraph, repeat($._inline), $._end),
    setext_heading: ($) =>
      seq(
        $._setext,
        repeat1($._inline),
        field("underline", $.setext_underline),
      ),
    indented_code_block: ($) =>
      seq($._indented, $.code_text, repeat($._code_continuation), $._end),
    link_reference_definition: ($) =>
      seq(
        $._definition,
        alias($._open_label, "["),
        $._label,
        alias($._close_label, "]"),
        alias($._colon, ":"),
        repeat($.block_quote_marker),
        $._destination,
        optional(seq(repeat($._split), $._title)),
      ),
    footnote_definition: ($) =>
      seq($._footnote, $._note_label, alias($._colon, ":"), $.paragraph),
    footnote_reference: ($) => $._note_label,
    _note_label: ($) =>
      seq(
        alias($._note_open, "["),
        alias($._caret, "^"),
        label($, $.footnote_label),
        alias($._close_label, "]"),
      ),
    _inline: ($) =>
      choice(
        $._split,
        $.text,
        $.soft_line_break,
        $.hard_line_break,
        $.backslash_escape,
        $.character_reference,
        $.inline_html,
        $.autolink,
        $.code_span,
        $.inline_math,
        $.emphasis,
        $.strong_emphasis,
        $.strikethrough,
        $.link,
        $.image,
        $.footnote_reference,
        $.extended_autolink,
      ),
    _split: ($) => choice($.block_quote_marker, $._more),
    character_reference: ($) =>
      seq(
        choice(
          seq(
            alias($._character_reference, "&"),
            field("name", $.reference_name),
          ),
          seq(
            choice(
              alias($._decimal_reference, "&#"),
              alias($._lower_hex_reference, "&#x"),
              alias($._upper_hex_reference, "&#X"),
            ),
            field("digits", $.reference_digits),
          ),
        ),
        alias($._semicolon, ";"),
      ),
    autolink: ($) =>
      seq(alias($._lt, "<"), choice($.uri, $.email_address), alias($._gt, ">")),
    uri: ($) =>
      address(
        $,
        $._uri,
        choice($.uri_text, alias($._address_text, $.uri_text)),
      ),
    email_address: ($) =>
      address(
        $,
        $._email_address,
        alias($._address_text, $.email_address_text),
      ),
    inline_math: ($) =>
      math($, pieces($, choice($.math_text, $.backslash_escape))),
    code_span: ($) =>
      seq(
        alias($._span_open, $.code_span_delimiter),
        repeat1(choice($.code_text, $.backslash_escape, $._newline, $._split)),
        alias($._span_close, $.code_span_delimiter),
      ),
    strong_emphasis: ($) =>
      delimited(
        $,
        $._strong_open,
        $._strong_close,
        $.strong_emphasis_delimiter,
      ),
    strikethrough: ($) =>
      delimited($, $._strike_open, $._strike_close, $.strikethrough_delimiter),
    emphasis: ($) =>
      delimited($, $._em_open, $._em_close, $.emphasis_delimiter),
    link: ($) => seq(alias($._link_open, "["), repeat($._inline), $._link_end),
    image: ($) =>
      seq(
        alias($._bang, "!"),
        alias($._image_open, "["),
        repeat($._inline),
        $._link_end,
      ),
    _link_end: ($) =>
      seq(
        alias($._link_close, "]"),
        optional(
          choice(
            seq(
              alias($._target_open, "("),
              repeat($.block_quote_marker),
              optional($._target),
              alias($._target_close, ")"),
            ),
            seq(
              alias($._open_label, "["),
              optional($._label),
              alias($._close_label, "]"),
            ),
          ),
        ),
      ),
    _target: ($) =>
      seq(
        $._destination,
        repeat($._split),
        optional(seq($._title, repeat($.block_quote_marker))),
      ),
    _label: ($) => label($, $.link_label),
    link_destination: ($) => prec.right(value($, $.destination_text)),
    _destination: ($) =>
      choice(
        field("destination", $.link_destination),
        seq(
          alias($._lt, "<"),
          optional(field("destination", $.link_destination)),
          alias($._gt, ">"),
        ),
      ),
    _title: ($) =>
      choice(
        title($, $._double_quote, '"'),
        title($, $._single_quote, "'"),
        title($, $._title_open, "(", $._title_close, ")"),
      ),
    extended_autolink: ($) => choice($.uri, $.email_address),
  },
});

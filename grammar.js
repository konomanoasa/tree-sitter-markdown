const delimited = ($, open, close, delimiter) =>
  seq(alias(open, delimiter), repeat1($._inline), alias(close, delimiter));

const line = ($, leaf) => seq($._code_line, $._line_prefix, optional(leaf));

const part = ($, name, leaf) => choice(field(name, leaf), $._split);

const math = ($, body) =>
  seq(
    field("opening", alias($._math_open, $.math_delimiter)),
    body,
    field("closing", alias($._math_close, $.math_delimiter)),
  );

const title = ($, open, opening, close = open, closing = opening) =>
  seq(
    alias(open, opening),
    repeat(part($, "title", $.link_title)),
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
    $.info_string,
    $._code_line,
    $._closing,
    $._newline,
    $._html,
    $.html_text,
    $._table,
    $._delimiters,
    $._row,
    $._cell,
    $._pipe,
    $.table_alignment,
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
    $.link_destination,
    $.text,
    $.soft_line_break,
    $.hard_line_break,
    $.backslash_escape,
    $.character_reference,
    $.inline_html,
    $._lt,
    $._gt,
    $.uri,
    $.email_address,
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
    $._bare_uri,
    $._bare_email,
    $._link_open,
    $._link_close,
    $._more,
    $._end,
    $._invalid,
  ],
  rules: {
    document: ($) => repeat($._block),
    _unmatchable: () => token(seq(/[\s\S]/, /[^\s\S]/)),
    _block: ($) => choice($._blank, $._quote_line, $._content),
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
    _quote_line: ($) => seq($._continued_quote, $.block_quote_marker),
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
        $._list,
        repeat1(
          seq(
            repeat(choice($._blank, $._quote_line)),
            choice($.list_item, $.task_list_item),
          ),
        ),
        $._close_list,
      ),
    _item_start: ($) =>
      seq($._item, $.list_marker, repeat(choice($._blank, $._quote_line))),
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
        choice($.task_checked, $.task_unchecked),
        repeat($._block),
        $._close_item,
      ),
    table: ($) =>
      seq(
        $.table_header,
        $._delimiters,
        $._line_prefix,
        $.table_delimiter_row,
        repeat(seq($._row, $._line_prefix, $.table_row)),
        $._end,
      ),
    table_header: ($) => seq($._table, repeat1($._table_part)),
    _table_part: ($) => choice(alias($._pipe, "|"), $.table_cell),
    table_cell: ($) => seq($._cell, repeat($._inline), $._end),
    table_delimiter_row: ($) =>
      repeat1(choice(alias($._pipe, "|"), $.table_alignment, $._more)),
    table_row: ($) => repeat1($._table_part),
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
      seq($._html, $.html_text, repeat(line($, $.html_text)), $._end),
    thematic_break: ($) => seq($._break, $._break_marker),
    paragraph: ($) => seq($._paragraph, repeat1($._inline), $._end),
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
        field("label", $.footnote_label),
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
    autolink: ($) =>
      seq(alias($._lt, "<"), choice($.uri, $.email_address), alias($._gt, ">")),
    inline_math: ($) => math($, $.math_text),
    code_span: ($) =>
      seq(
        alias($._span_open, $.code_span_delimiter),
        repeat1(choice($.code_text, $._newline, $._split)),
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
    _label: ($) =>
      seq(field("label", $.link_label), repeat(part($, "label", $.link_label))),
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
    extended_autolink: ($) =>
      choice(alias($._bare_uri, $.uri), alias($._bare_email, $.email_address)),
  },
});

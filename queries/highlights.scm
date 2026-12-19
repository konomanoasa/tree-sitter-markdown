[
  (atx_marker)
  (setext_underline)
] @markup.heading

(atx_heading
  (text) @markup.heading)

(setext_heading
  (text) @markup.heading)

(block_quote_marker) @markup.quote

(alert_type) @keyword

(alert
  "!" @punctuation.delimiter)

(list_marker) @markup.list

(task_checked) @markup.list.checked

(task_unchecked) @markup.list.unchecked

(emphasis
  (text) @markup.italic)

(strong_emphasis
  (text) @markup.strong)

(strikethrough
  (text) @markup.strikethrough)

(code_span
  (code_text) @markup.raw)

(fenced_code_block
  (code_text) @markup.raw.block)

(indented_code_block
  (code_text) @markup.raw.block)

(info_string) @label

(math_text) @markup.math

[
  (inline_html)
  (html_text)
] @markup.raw

(link
  (text) @markup.link.label)

(image
  (text) @markup.link.label)

(link_label) @markup.link.label

[
  (link_destination)
  (uri)
  (email_address)
] @markup.link.url

(link_title) @string

(backslash_escape) @string.escape

(character_reference) @character.special

(image
  "!" @punctuation.special)

(footnote_label) @label

"^" @character.special

[
  "["
  "]"
  "("
  ")"
  "<"
  ">"
] @punctuation.bracket

[
  (emphasis_delimiter)
  (strong_emphasis_delimiter)
  (strikethrough_delimiter)
  (code_span_delimiter)
  (code_fence)
  (math_delimiter)
  (thematic_break)
  (table_alignment)
  ":"
  "|"
  "'"
  "\""
] @punctuation.delimiter

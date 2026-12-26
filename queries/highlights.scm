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

(list_number) @number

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

(info_string_text) @label

(math_text) @markup.math

[
  (html_text)
  (cdata_text)
  (processing_text)
  (declaration_text)
] @markup.raw

(tag_name) @tag

(start_tag
  [
    "<"
    "/"
    ">"
  ] @tag.delimiter)

(end_tag
  [
    "<"
    "/"
    ">"
  ] @tag.delimiter)

(attribute_name) @tag.attribute

"=" @operator

[
  (attribute_text)
  (doctype_identifier_text)
] @string

(doctype_name) @constant

[
  "<!--"
  (comment_text)
  "-->"
] @comment

[
  (processing_target)
  (declaration_keyword)
  (doctype_keyword)
  (cdata_keyword)
] @keyword

(processing_instruction
  [
    "<"
    "?"
    ">"
  ] @punctuation.delimiter)

(declaration
  [
    "<"
    "!"
    ">"
  ] @punctuation.delimiter)

(doctype
  [
    "<"
    "!"
    ">"
  ] @punctuation.delimiter)

(cdata_section
  [
    "<"
    "!"
    "["
    "]"
    ">"
  ] @punctuation.delimiter)

(link
  (text) @markup.link.label)

(image
  (text) @markup.link.label)

(link_label) @markup.link.label

[
  (destination_text)
  (uri_text)
  (email_address_text)
] @markup.link.url

(link_title) @string

(backslash_escape) @string.escape

(character_reference
  [
    "&"
    "&#"
    "&#x"
    "&#X"
    (reference_name)
    (reference_digits)
    ";"
  ] @character.special)

(image
  "!" @punctuation.special)

(footnote_label) @label

"^" @character.special

(link
  [
    "["
    "]"
    "("
    ")"
    "<"
    ">"
  ] @punctuation.bracket)

(image
  [
    "["
    "]"
    "("
    ")"
    "<"
    ">"
  ] @punctuation.bracket)

(link_reference_definition
  [
    "["
    "]"
    "("
    ")"
    "<"
    ">"
  ] @punctuation.bracket)

(autolink
  [
    "<"
    ">"
  ] @punctuation.bracket)

(footnote_reference
  [
    "["
    "]"
  ] @punctuation.bracket)

(footnote_definition
  [
    "["
    "]"
  ] @punctuation.bracket)

(alert
  [
    "["
    "]"
  ] @punctuation.bracket)

(task_list_item
  [
    "["
    "]"
  ] @punctuation.bracket)

[
  (emphasis_delimiter)
  (strong_emphasis_delimiter)
  (strikethrough_delimiter)
  (code_span_delimiter)
  (code_fence)
  (math_delimiter)
  (thematic_break)
  (table_delimiter)
  "|"
  "'"
  "\""
] @punctuation.delimiter

(link_reference_definition
  ":" @punctuation.delimiter)

(footnote_definition
  ":" @punctuation.delimiter)

(table_alignment
  ":" @punctuation.special)

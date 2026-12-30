#include "tree_sitter/parser.h"
#include "tree_sitter/alloc.h"
#include "tokens.h"
#include "characters.h"
#include "entities.h"
#include <stddef.h>
#include <string.h>

typedef enum Token Kind;

typedef struct Context Context;

typedef struct {
  TSLexer *lexer;
  int32_t *data;
  uint32_t size, capacity;
  const Context *container;
  bool starts_line, failed;
} Input;

typedef struct {
  uint32_t start, end;
  Kind kind;
  uint32_t close;
  uint32_t previous, count, rest;
  unsigned flags;
} Token;

typedef struct {
  Token *data;
  uint32_t size, capacity;
  bool failed;
} Tokens;

typedef struct {
  uint32_t pos, column, remaining;
} Position;

enum { NORMAL, INDENT, BRIDGED, FENCED, MATH, FINISHED, ALIGN, DATA };

typedef struct {
  uint32_t fence_length;
  uint16_t mode;
  uint8_t fence_char, fence_indent;
} Leaf;

struct Context {
  uint32_t depth, matched;
  Position next;
  Leaf leaf;
  uint16_t ending;
  bool first, between, continuing, task, tableless;
  uint8_t levels[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
};

// Beyond the limit, PART reindexes, WHOLE has no matches, CUT cannot decide.
enum { PART, WHOLE, CUT };

typedef struct {
  uint8_t mode, quote;
  bool closing, literal;
} Html;

// Bytewise state comparisons require no padding.
typedef struct {
  uint32_t bracket, limit;
  uint16_t references, pending, saved;
  uint8_t matches;
  bool least;
  Html html;
  Context context;
} State;

#define HEADER_SIZE offsetof(State, context.levels)
#define QUEUE_SIZE (TREE_SITTER_SERIALIZATION_BUFFER_SIZE - HEADER_SIZE)
#define MAX_PARENTHESES 32
#define MAX_LABEL_LENGTH 999
#define NONE UINT32_MAX
#define MIN_QUEUE 64
#define MIN_TABLE 16
#define LEAST_LIMIT (8 * MIN_TABLE)
#define QUOTE_MARKER 0x110000
#define COUNT(array) (sizeof(array) / sizeof(*(array)))

typedef struct {
  State state;
  uint8_t bytes[QUEUE_SIZE];
} Scanner;

static void *grow(void *data, uint32_t *capacity, size_t width) {
  if (*capacity > UINT32_MAX / 2) return NULL;
  uint32_t next = *capacity ? 2 * *capacity : 16;
  if (next > SIZE_MAX / width) return NULL;
  void *result = ts_realloc(data, width * next);
  if (result) *capacity = next;
  return result;
}

static bool horizontal(int32_t c) {
  return c == ' ' || c == '\t';
}
static bool newline(int32_t c) {
  return c == '\n' || c == '\r';
}
static bool line_stop(int32_t c) {
  return newline(c) || c < 0;
}
static bool space(int32_t c) {
  return horizontal(c) || line_stop(c);
}
static bool ascii_space(int32_t c) {
  return space(c) || c == '\f';
}
static bool any_space(int32_t c) {
  return ascii_space(c) || c == '\v';
}
static bool ascii_control(int32_t c) {
  return (c >= 0 && c < 32) || c == 127;
}
static bool punctuation(int32_t c) {
  return (c >= '!' && c <= '/') ||
    (c >= ':' && c <= '@') ||
    (c >= '[' && c <= '`') ||
    (c >= '{' && c <= '~');
}
static bool digit(int32_t c) {
  return c >= '0' && c <= '9';
}
static bool alpha(int32_t c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}
static bool alnum(int32_t c) {
  return alpha(c) || digit(c);
}
static bool one_of(int32_t c, const char *chars) {
  return c > 0 && c < 128 && strchr(chars, c);
}
static int32_t fold(int32_t c) {
  return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static bool in_ranges(int32_t c, const int32_t ranges[][2], size_t count) {
  size_t lo = 0, hi = count;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (c < ranges[mid][0]) hi = mid;
    else if (c > ranges[mid][1]) lo = mid + 1;
    else return true;
  }
  return false;
}

static bool unicode_space(int32_t c) {
  if (c < 128) return ascii_space(c);
  return in_ranges(c, space_separator_ranges, COUNT(space_separator_ranges));
}

static bool wide_space(int32_t c) {
  return any_space(c) || unicode_space(c);
}

static bool unicode_punctuation(int32_t c) {
  if (c < 128) return punctuation(c);
  return in_ranges(c, punctuation_ranges, COUNT(punctuation_ranges));
}

static Position
margin_at(Input *s, uint32_t pos, const Context *ctx, Tokens *items);

static bool ended(const TSLexer *lexer) {
  return !lexer->lookahead && lexer->eof(lexer);
}

static int32_t take_scalar(TSLexer *lexer, bool skip) {
  int32_t first = lexer->lookahead;
  lexer->advance(lexer, skip);
  if (first < 0xd800 || first > 0xdfff) return first;
  int32_t low = lexer->lookahead;
  if (first > 0xdbff || low < 0xdc00 || low > 0xdfff) return -1;
  lexer->advance(lexer, skip);
  return 0x10000 + ((first - 0xd800) << 10) + (low - 0xdc00);
}

static bool read_to(Input *s, uint32_t pos) {
  while (pos >= s->size) {
    if (s->failed || ended(s->lexer)) return false;
    if (s->size == s->capacity) {
      int32_t *next = grow(s->data, &s->capacity, sizeof(*s->data));
      if (!next) {
        s->failed = true;
        return false;
      }
      s->data = next;
    }
    uint32_t start = s->size++;
    int32_t c = take_scalar(s->lexer, false);
    s->data[start] = c ? c : 0xfffd;
    if (s->container && (start ? newline(s->data[start - 1]) : s->starts_line))
      margin_at(s, start, s->container, NULL);
  }
  return true;
}

static int32_t at(Input *s, uint32_t pos) {
  return pos < s->size || read_to(s, pos) ? s->data[pos] : -1;
}

static bool undecodable(Input *s, uint32_t pos) {
  return read_to(s, pos) && s->data[pos] < 0;
}

static bool ends_line(Input *s, uint32_t pos) {
  return !read_to(s, pos) || newline(s->data[pos]);
}

static bool escape_at(Input *s, uint32_t pos) {
  return at(s, pos) == '\\' && punctuation(at(s, pos + 1));
}

static Token *push(Tokens *tokens, Kind kind, uint32_t start, uint32_t end) {
  if (!tokens || tokens->failed) return NULL;
  if (tokens->size == tokens->capacity) {
    Token *next = grow(tokens->data, &tokens->capacity, sizeof(Token));
    if (!next) {
      tokens->failed = true;
      return NULL;
    }
    tokens->data = next;
  }
  Token *t = &tokens->data[tokens->size++];
  *t = (Token){.start = start, .end = end, .kind = kind};
  return t;
}

static void push_open(
  Tokens *tokens,
  Kind kind,
  uint32_t start,
  uint32_t end,
  uint32_t close
) {
  Token *t = push(tokens, kind, start, end);
  if (t) t->close = close;
}

static uint32_t line_end(Input *s, uint32_t pos) {
  while (!line_stop(at(s, pos))) pos++;
  return pos;
}

static uint32_t next_line(Input *s, uint32_t pos) {
  bool paired = at(s, pos++) == '\r' &&
    (pos < s->size ? s->data[pos] : s->lexer->lookahead) == '\n';
  return paired && read_to(s, pos) ? pos + 1 : pos;
}

static uint32_t spaces(Input *s, uint32_t pos) {
  while (horizontal(at(s, pos))) pos++;
  return pos;
}

static uint32_t whitespace(Input *s, uint32_t pos, uint32_t end) {
  while (pos < end && (space(at(s, pos)) || at(s, pos) == QUOTE_MARKER)) pos++;
  return pos;
}

static Token line_markers(Input *s, uint32_t pos) {
  Token markers = {.kind = BLOCK_QUOTE_MARKER, .start = pos, .end = pos};
  for (; at(s, pos) == QUOTE_MARKER; pos = spaces(s, pos)) markers.end = ++pos;
  return markers;
}

static uint32_t quote_markers(
  Input *s,
  Tokens *items,
  uint32_t pos,
  uint32_t end,
  bool continued
) {
  for (uint32_t lines = 0; pos < end && lines < QUEUE_SIZE; pos++) {
    if (at(s, pos) != QUOTE_MARKER) continue;
    uint32_t last = line_markers(s, pos).end;
    push(items, continued ? CONTINUED_QUOTE : BLOCK_QUOTE_MARKER, pos, last);
    pos = last - 1;
    lines++;
  }
  return pos;
}

static uint32_t padding(Input *s, uint32_t pos) {
  while (!line_stop(at(s, pos)) && any_space(at(s, pos))) pos++;
  return pos;
}

static uint32_t any_whitespace(Input *s, uint32_t pos, uint32_t end) {
  while (pos < end && (any_space(at(s, pos)) || at(s, pos) == QUOTE_MARKER))
    pos++;
  return pos;
}

static uint32_t trim(Input *s, uint32_t pos, uint32_t end) {
  while (end > pos && horizontal(at(s, end - 1))) end--;
  return end;
}

static uint32_t trim_whitespace(Input *s, uint32_t pos, uint32_t end) {
  while (end > pos && any_space(at(s, end - 1))) end--;
  return end;
}

static Position indent(Input *s, Position p, uint32_t width) {
  while (width) {
    if (!p.remaining) {
      int32_t c = at(s, p.pos);
      if (!horizontal(c)) break;
      p.pos++;
      p.remaining = c == '\t' ? 4 - p.column % 4 : 1;
    }
    uint32_t n = width < p.remaining ? width : p.remaining;
    p.remaining -= n;
    width -= n;
    p.column += n;
  }
  return p;
}

static uint32_t rest_start(Position p) {
  return p.pos - (p.remaining > 0);
}

static Position after_marker(Input *s, Position p, uint32_t length) {
  p.pos += length;
  p.column += length;
  return indent(s, p, 1);
}

static uint32_t run(Input *s, uint32_t pos) {
  int32_t c = at(s, pos);
  do pos++;
  while (c >= 0 && at(s, pos) == c);
  return pos;
}

static bool rule(Input *s, uint32_t pos) {
  int32_t c = at(s, pos);
  if (!one_of(c, "-*_")) return false;
  unsigned count = 0;
  for (; !line_stop(at(s, pos)); pos++) {
    if (at(s, pos) == c) count++;
    else if (!horizontal(at(s, pos))) return false;
  }
  return count >= 3;
}

typedef struct {
  uint32_t body, end;
  Kind kind;
} ParagraphLine;

typedef struct {
  Context *ctx;
  uint32_t body;
  bool heading;
} Lines;

static ParagraphLine following_line(Input *s, uint32_t eol, Lines *lines);

static uint32_t
continuation_body(Input *s, uint32_t eol, uint32_t end, Lines *lines) {
  if (end < NONE) return whitespace(s, eol, end);
  return following_line(s, eol, lines).body;
}

static bool escaped_pipe(Input *s, uint32_t pos) {
  return at(s, pos) == '\\' && at(s, pos + 1) == '|';
}

static uint32_t
label_end(Input *s, uint32_t open, uint32_t end, bool cell, Lines *lines) {
  unsigned length = 0;
  bool nonblank = false;
  for (uint32_t i = open + 1; i < end && length <= MAX_LABEL_LENGTH; i++) {
    int32_t c = at(s, i);
    if (c == ']') return nonblank || i == open + 1 ? i : 0;
    if (c == '[' || c < 0) break;
    if (newline(c)) {
      length += next_line(s, i) - i;
      uint32_t next = continuation_body(s, i, end, lines);
      if (!next) return 0;
      i = next - 1;
      continue;
    }
    nonblank |= !any_space(c);
    if (cell && escaped_pipe(s, i)) i++;
    else if (escape_at(s, i)) {
      i += 1 + (cell && escaped_pipe(s, i + 1));
      length++;
    }
    length++;
  }
  return 0;
}

static uint32_t note_end(Input *s, uint32_t pos, uint32_t end, bool cell) {
  if (at(s, pos) != '[' || at(s, pos + 1) != '^') return 0;
  unsigned length = 1;
  for (uint32_t i = pos + 2; i < end; i++) {
    int32_t c = at(s, i);
    if (c == ']') return length > 1 ? i : 0;
    if (cell && escaped_pipe(s, i)) i++;
    else if (wide_space(c) || c == '[' || c == '\\') break;
    if (++length > MAX_LABEL_LENGTH) break;
  }
  return 0;
}

static uint32_t note_definition(Input *s, uint32_t pos, uint32_t end) {
  uint32_t close = note_end(s, pos, end, false);
  if (!close || at(s, close + 1) != ':') return 0;
  return padding(s, close + 2) < end ? close : 0;
}

static uint32_t destination_end(Input *s, uint32_t start, uint32_t end) {
  bool angled = at(s, start) == '<';
  unsigned depth = 0;
  uint32_t i = start + angled;
  for (; i < end; i++) {
    int32_t c = at(s, i);
    if (escape_at(s, i)) i++;
    else if (angled) {
      if (c == '>') return i + 1;
      if (c == '<' || line_stop(c)) return 0;
    } else {
      if (any_space(c) || (c == ')' && !depth)) break;
      if (ascii_control(c)) return 0;
      if (c == '(' && ++depth > MAX_PARENTHESES) return 0;
      if (c == ')') depth--;
    }
  }
  return angled || depth ? 0 : i;
}

static uint32_t
title_end(Input *s, uint32_t start, uint32_t end, Lines *lines) {
  int32_t open = at(s, start);
  if (!one_of(open, "\"'(")) return 0;
  int32_t close = open == '(' ? ')' : open;
  for (uint32_t i = start + 1; i < end; i++) {
    int32_t c = at(s, i);
    if (c == close) return i + 1;
    if (escape_at(s, i)) i++;
    else if (newline(c)) {
      if (!continuation_body(s, i, end, lines)) break;
    } else if (c < 0 || (c == '(' && open == '(')) break;
  }
  return 0;
}

static uint32_t target_end(Input *s, uint32_t open, uint32_t end) {
  if (open >= end || at(s, open) != '(') return 0;
  uint32_t start = any_whitespace(s, open + 1, end);
  uint32_t finish = destination_end(s, start, end);
  if (!finish) return 0;
  uint32_t stop = any_whitespace(s, finish, end);
  if (stop > finish && at(s, stop) != ')') {
    uint32_t title = title_end(s, stop, end, NULL);
    if (!title) return 0;
    stop = any_whitespace(s, title, end);
  }
  return at(s, stop) == ')' ? stop : 0;
}

static uint32_t definition_continuation(Input *s, uint32_t eol, Lines *lines) {
  uint32_t body = continuation_body(s, eol, NONE, lines);
  return body ? padding(s, body) : 0;
}

static uint32_t definition_end(Input *s, uint32_t pos, Lines *lines) {
  uint32_t begin = padding(s, pos);
  if (newline(at(s, begin))) begin = definition_continuation(s, begin, lines);
  uint32_t finish = begin ? destination_end(s, begin, NONE) : 0;
  if (!finish || finish == begin) return 0;
  uint32_t title = padding(s, finish), eol = title;
  if (line_stop(at(s, eol))) title = definition_continuation(s, eol, lines);
  else if (title == finish) return 0;
  uint32_t stop = title ? title_end(s, title, NONE, lines) : 0;
  if (stop && line_stop(at(s, padding(s, stop)))) return stop;
  return line_stop(at(s, eol)) ? finish : 0;
}

static const struct {
  Kind leaf, closer;
} values[] = {
  [OPEN_LABEL] = {LINK_LABEL, CLOSE_LABEL},
  [NOTE_OPEN] = {FOOTNOTE_LABEL, CLOSE_LABEL},
  [MATH_OPEN] = {MATH_TEXT, MATH_CLOSE},
  [LT] = {DESTINATION_TEXT, GT},
  [DOUBLE_QUOTE] = {LINK_TITLE, DOUBLE_QUOTE},
  [SINGLE_QUOTE] = {LINK_TITLE, SINGLE_QUOTE},
  [TITLE_OPEN] = {LINK_TITLE, TITLE_CLOSE},
  [DESTINATION_TEXT] = {DESTINATION_TEXT, BLANK},
  [URI_TEXT] = {URI_TEXT, END},
  [ADDRESS_TEXT] = {ADDRESS_TEXT, END}
};

static uint32_t
close_value(Input *s, Tokens *items, Kind open, uint32_t close) {
  Kind closer = values[open].closer;
  if (closer == BLANK) return close;
  uint32_t end = close + (closer != END);
  if (closer == MATH_CLOSE && at(s, end) == '$') end++;
  push(items, closer, close, end);
  return end;
}

static uint32_t
emit_value(Input *s, Tokens *items, Kind open, uint32_t pos, uint32_t close) {
  push_open(items, open, pos, pos + 1, close);
  if (pos + 1 < close) push(items, values[open].leaf, pos + 1, close);
  return close_value(s, items, open, close);
}

static void note_label(Input *s, Tokens *items, uint32_t pos, uint32_t close) {
  push_open(items, NOTE_OPEN, pos, pos + 1, close);
  push(items, CARET, pos + 1, pos + 2);
  push(items, FOOTNOTE_LABEL, pos + 2, close);
  close_value(s, items, NOTE_OPEN, close);
}

static void emit_title(Input *s, Tokens *items, uint32_t pos, uint32_t stop) {
  uint32_t title = any_whitespace(s, pos, stop);
  quote_markers(s, items, pos, title, false);
  int32_t c = at(s, title);
  Kind open = c == '"' ? DOUBLE_QUOTE : c == '\'' ? SINGLE_QUOTE : TITLE_OPEN;
  uint32_t end = title_end(s, title, stop, NULL);
  if (!end) return;
  emit_value(s, items, open, title, end - 1);
  quote_markers(s, items, end, stop, false);
}

static void emit_target(Input *s, Tokens *items, uint32_t pos, uint32_t stop) {
  uint32_t begin = any_whitespace(s, pos, stop);
  uint32_t end = destination_end(s, begin, stop);
  quote_markers(s, items, pos, begin, false);
  if (at(s, begin) == '<') emit_value(s, items, LT, begin, end - 1);
  else if (begin < end) push_open(items, DESTINATION_TEXT, begin, end, end);
  emit_title(s, items, end, stop);
}

static void
emit_definition(Input *s, Tokens *items, uint32_t colon, uint32_t finish) {
  push(items, COLON, colon, colon + 1);
  emit_target(s, items, colon + 1, finish);
}

typedef struct {
  uint32_t close, finish;
} Definition;

static Definition definition(Input *s, uint32_t pos, Context *ctx) {
  Lines lines = {.ctx = ctx, .body = pos, .heading = true};
  uint32_t close =
    at(s, pos) == '[' ? label_end(s, pos, NONE, false, &lines) : 0;
  if (!close || close == pos + 1 || at(s, close + 1) != ':')
    return (Definition){0};
  return (Definition){close, definition_end(s, close + 2, &lines)};
}

typedef struct {
  uint32_t start, end, ordinal;
  // 0 = unmatched, 1 = passed, otherwise last definition ordinal + 2.
  uint32_t definition;
  bool cell, note;
} Label;

typedef struct {
  Label *data;
  uint32_t size, capacity;
} Labels;

typedef struct {
  Labels defined, notes, used;
  uint32_t slots;
  uint8_t *matches;
} Index;

typedef struct {
  uint32_t pos, end;
  const int32_t *expansion;
  unsigned remaining;
  bool cell;
} LabelCursor;

static LabelCursor cursor(Input *s, Label label) {
  uint32_t i = any_whitespace(s, label.start, label.end);
  return (LabelCursor){.pos = i, .end = label.end, .cell = label.cell};
}

static int32_t label_char(Input *s, LabelCursor *it) {
  if (it->remaining) {
    it->remaining--;
    return *it->expansion++;
  }
  if (it->pos >= it->end) return -1;
  if (it->cell && escaped_pipe(s, it->pos)) it->pos++;
  int32_t c = at(s, it->pos++);
  if (any_space(c)) {
    it->pos = any_whitespace(s, it->pos, it->end);
    return it->pos < it->end ? ' ' : -1;
  }
  if (c < 128) return fold(c);
  size_t lo = 0, hi = COUNT(case_folds);
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    const int32_t *entry = case_folds[mid];
    if (c < entry[0]) hi = mid;
    else if (c > entry[0]) lo = mid + 1;
    else {
      it->expansion = entry + 2;
      it->remaining = (entry[2] != 0) + (entry[3] != 0);
      return entry[1];
    }
  }
  return c;
}

static int compare_labels(Input *s, Label a, Label b) {
  LabelCursor i = cursor(s, a), j = cursor(s, b);
  for (;;) {
    int32_t c = label_char(s, &i), d = label_char(s, &j);
    if (c != d) return c < d ? -1 : 1;
    if (c < 0) return 0;
  }
}

static size_t unused(const Scanner *scanner) {
  const State *state = &scanner->state;
  size_t used = state->context.depth + state->references + state->pending;
  return used < QUEUE_SIZE ? QUEUE_SIZE - used : 0;
}

static void put_byte(Scanner *scanner, uint8_t byte) {
  State *state = &scanner->state;
  if (unused(scanner))
    scanner->bytes[state->references + state->pending++] = byte;
}

static void put(Scanner *scanner, uint32_t value) {
  for (; value >= 128; value >>= 7) put_byte(scanner, (uint8_t)(value | 128));
  put_byte(scanner, (uint8_t)value);
}

typedef char kind_fits_in_byte[2 * INVALID + 1 <= UINT8_MAX ? 1 : -1];

static void
put_token(Scanner *scanner, Kind kind, uint32_t skip, uint32_t length) {
  put_byte(scanner, (uint8_t)(2 * kind + (skip > 0)));
  if (skip) put(scanner, skip);
  put(scanner, length);
}

static uint32_t get(const uint8_t *bytes, unsigned *offset) {
  uint32_t value = 0;
  for (unsigned shift = 0; shift < 32; shift += 7) {
    uint8_t byte = bytes[(*offset)++];
    value |= (uint32_t)(byte & 127) << shift;
    if (!(byte & 128)) break;
  }
  return value;
}

static uint32_t equal_bytes(const uint8_t *bytes, uint32_t i, uint32_t size) {
  uint32_t end = i + 1;
  while (end < size && bytes[end] == bytes[i]) end++;
  return end;
}

static void pack_matches(Scanner *scanner, const uint8_t *bits, uint32_t size) {
  State *state = &scanner->state;
  state->references = state->pending = 0;
  for (uint32_t i = 0, end; i < size; i = end) {
    end = equal_bytes(bits, i, size);
    const bool equal = end - i > 2;
    while (!equal && end < size) {
      uint32_t next = equal_bytes(bits, end, size);
      if (next - end > 2) break;
      end = next;
    }
    put(scanner, 2 * (end - i) + equal);
    for (uint32_t n = i; n < (equal ? i + 1 : end); n++)
      put_byte(scanner, bits[n]);
  }
  state->references = state->pending;
  state->pending = 0;
}

static bool matched(const Scanner *scanner, uint32_t index) {
  uint32_t n = index / 8;
  for (unsigned offset = 0; offset < scanner->state.references;) {
    uint32_t head = get(scanner->bytes, &offset), length = head / 2;
    bool equal = head % 2;
    if (n < length)
      return scanner->bytes[offset + (equal ? 0 : n)] & (1u << (index % 8));
    n -= length;
    offset += equal ? 1 : length;
  }
  return false;
}

typedef struct {
  Kind kind;
  uint32_t end, label;
  bool cell, footnote;
} Block;

static Block boundary(Kind kind, uint32_t end) {
  return (Block){.kind = kind, .end = end};
}

static Kind opening(Tokens *items, Kind kind, uint32_t pos) {
  if (!pos) return kind;
  push(items, kind, pos, pos);
  return BLANK;
}

static bool literal(Input *s, uint32_t pos, const char *str) {
  for (; *str; str++, pos++)
    if (fold(at(s, pos)) != *str) return false;
  return true;
}

static bool exact(Input *s, uint32_t pos, const char *str) {
  for (; *str; str++, pos++)
    if (at(s, pos) != *str) return false;
  return true;
}

static uint32_t atx(Input *s, uint32_t pos) {
  if (at(s, pos) != '#') return 0;
  uint32_t after = run(s, pos);
  return after - pos <= 6 && space(at(s, after)) ? after : 0;
}

static uint32_t next_ticks(Input *s, uint32_t pos, uint32_t end) {
  while (pos < end && at(s, pos) != '`') pos++;
  return pos;
}

static uint32_t fence(Input *s, uint32_t pos, uint32_t end) {
  int32_t c = at(s, pos);
  if (!one_of(c, "~`")) return 0;
  uint32_t after = run(s, pos);
  if (after - pos < 3) return 0;
  return c == '~' || next_ticks(s, after, end) == end ? after : 0;
}

static bool html_name_start(int32_t c, bool attribute) {
  return alpha(c) || (attribute && one_of(c, "_:"));
}

static uint32_t html_name(Input *s, uint32_t pos, bool attribute) {
  int32_t c = at(s, pos);
  if (!html_name_start(c, attribute)) return pos;
  do c = at(s, ++pos);
  while (alnum(c) || c == '-' || (attribute && one_of(c, "_.:")));
  return pos;
}

static bool xml_name_char(int32_t c, bool first) {
  static const int32_t starts[][2] = {
    {0xc0, 0xd6},
    {0xd8, 0xf6},
    {0xf8, 0x2ff},
    {0x370, 0x37d},
    {0x37f, 0x1fff},
    {0x200c, 0x200d},
    {0x2070, 0x218f},
    {0x2c00, 0x2fef},
    {0x3001, 0xd7ff},
    {0xf900, 0xfdcf},
    {0xfdf0, 0xfffd},
    {0x10000, 0xeffff}
  };
  static const int32_t others[][2] =
    {{'-', '.'}, {'0', '9'}, {0xb7, 0xb7}, {0x300, 0x36f}, {0x203f, 0x2040}};
  return html_name_start(c, true) ||
    in_ranges(c, starts, COUNT(starts)) ||
    (!first && in_ranges(c, others, COUNT(others)));
}

static bool bare_value(int32_t c) {
  return !any_space(c) && !one_of(c, "\"'`=<>");
}

static uint32_t tag_end(Input *s, uint32_t pos, uint32_t end) {
  uint32_t i = pos + 1;
  bool closing = at(s, i) == '/';
  if (closing) i++;
  uint32_t name_start = i;
  i = html_name(s, i, false);
  if (i == name_start) return 0;
  if (closing) {
    i = any_whitespace(s, i, end);
    return at(s, i) == '>' ? i + 1 : 0;
  }
  for (;;) {
    uint32_t name = any_whitespace(s, i, end);
    int32_t c = at(s, name);
    if (c == '>') return name + 1;
    if (c == '/' && at(s, name + 1) == '>') return name + 2;
    if (i == name) return 0;
    i = html_name(s, name, true);
    if (i == name) return 0;
    uint32_t assign = any_whitespace(s, i, end);
    if (at(s, assign) != '=') continue;
    i = any_whitespace(s, assign + 1, end);
    uint32_t value = i;
    c = at(s, i);
    if (one_of(c, "\"'")) {
      do i++;
      while (i < end && at(s, i) != c);
      if (i++ == end) return 0;
    } else
      while (i < end && bare_value(at(s, i))) i++;
    if (i == value) return 0;
  }
}

enum {
  H_DATA,
  H_NAME,
  COMMENT = 2,
  INSTRUCTION,
  DECLARATION,
  CDATA,
  H_TAG,
  H_EQUALS,
  H_VALUE,
  H_INSTRUCTION_BODY,
  H_DECLARATION_BODY,
  H_DOCTYPE_NAME,
  H_DOCTYPE_EXTERNAL,
  H_PUBLIC_IDENTIFIER,
  H_SYSTEM_IDENTIFIER,
  H_DOCTYPE_END,
  H_QUOTED,
  H_BARE,
  H_TARGET,
  H_KEYWORD,
  H_CDATA,
  H_BRACKET,
  H_STOP,
  H_START_TAG,
  H_END_TAG
};

static const struct {
  const char *ending;
  Kind body;
} html_forms[] = {
  [COMMENT] = {"-->", COMMENT_TEXT},
  [INSTRUCTION] = {"?>", PROCESSING_TEXT},
  [DECLARATION] = {">", DECLARATION_TEXT},
  [CDATA] = {"]]>", CDATA_TEXT}
};

static unsigned html_form(Input *s, uint32_t pos, uint32_t end) {
  if (pos + 1 >= end) return 0;
  int32_t c = at(s, pos + 1);
  if (c == '?') return INSTRUCTION;
  if (c != '!' || pos + 2 >= end) return 0;
  if (end - pos >= 4 && exact(s, pos, "<!--")) return COMMENT;
  if (end - pos >= 9 && exact(s, pos, "<![CDATA[")) return CDATA;
  c = at(s, pos + 2);
  return c >= 'A' && c <= 'Z' ? DECLARATION : 0;
}

static uint32_t declaration_name(Input *s, uint32_t pos, uint32_t end) {
  while (pos < end && at(s, pos) >= 'A' && at(s, pos) <= 'Z') pos++;
  return pos;
}

static unsigned html_start(Input *s, uint32_t pos, uint32_t end) {
  if (at(s, pos) != '<') return 0;
  unsigned form = html_form(s, pos, end);
  if (form) return form;
  static const char *const tags[] = {
    "script",
    "pre",
    "style",
    "address",
    "article",
    "aside",
    "base",
    "basefont",
    "blockquote",
    "body",
    "caption",
    "center",
    "col",
    "colgroup",
    "dd",
    "details",
    "dialog",
    "dir",
    "div",
    "dl",
    "dt",
    "fieldset",
    "figcaption",
    "figure",
    "footer",
    "form",
    "frame",
    "frameset",
    "h1",
    "h2",
    "h3",
    "h4",
    "h5",
    "h6",
    "head",
    "header",
    "hr",
    "html",
    "iframe",
    "legend",
    "li",
    "link",
    "main",
    "menu",
    "menuitem",
    "nav",
    "noframes",
    "ol",
    "optgroup",
    "option",
    "p",
    "param",
    "section",
    "source",
    "summary",
    "table",
    "tbody",
    "td",
    "tfoot",
    "th",
    "thead",
    "title",
    "tr",
    "track",
    "ul"
  };
  bool closing = at(s, pos + 1) == '/';
  uint32_t name = pos + 1 + closing;
  for (unsigned i = 0; i < COUNT(tags); i++) {
    bool raw = i < 3;
    if ((closing && raw) || !literal(s, name, tags[i])) continue;
    uint32_t p = name + (uint32_t)strlen(tags[i]);
    if (any_space(at(s, p)) || at(s, p) == '>') return raw ? 1 : 6;
    if (at(s, p) == '/' && at(s, p + 1) == '>') return raw ? 0 : 6;
  }
  uint32_t stop = tag_end(s, pos, end);
  return stop && padding(s, stop) == end ? 7 : 0;
}

static bool raw_end(Input *s, uint32_t pos) {
  return at(s, pos) == '<' &&
    (literal(s, pos, "</script>") ||
      literal(s, pos, "</style>") ||
      literal(s, pos, "</pre>"));
}

typedef struct {
  uint32_t end;
  Position content;
  uint8_t type;
  bool first;
} Marker;

static Marker marker(Input *s, Position start) {
  static const char signs[] = "-+*.)";
  uint32_t pos = start.pos, p = pos;
  while (digit(at(s, p)) && p - pos < 9) p++;
  bool ordered = p > pos;
  int32_t c = at(s, p);
  if (!one_of(c, ordered ? ".)" : "-+*") || !space(at(s, p + 1)))
    return (Marker){0};
  uint8_t type = (uint8_t)(strchr(signs, c) - signs + 1);
  uint32_t after = p + 1;
  Position next = {.pos = after, .column = start.column + after - pos};
  Position content = indent(s, next, 5);
  if (line_stop(at(s, content.pos)) || content.column - next.column > 4) {
    content = after_marker(s, start, after - pos);
    content.column = next.column + 1;
  }
  while (at(s, pos) == '0') pos++;
  bool first = !ordered || (p == pos + 1 && at(s, pos) == '1');
  return (Marker){after, content, type, first};
}

enum { MIN_ITEM_WIDTH = 2, ITEM_WIDTH_MASK = 15, BLANK_START = 16 };

static bool continuation(Input *s, Position *pos, uint8_t frame) {
  if (frame) {
    unsigned width = MIN_ITEM_WIDTH + (frame & ITEM_WIDTH_MASK);
    Position next = indent(s, *pos, width);
    if (next.column - pos->column < width && !line_stop(at(s, next.pos)))
      return false;
    *pos = next;
  } else {
    Position m = indent(s, *pos, 4);
    int32_t c = at(s, m.pos);
    if (m.column - pos->column >= 4 || (c != '>' && c != QUOTE_MARKER))
      return false;
    s->data[m.pos] = QUOTE_MARKER;
    *pos = after_marker(s, m, 1);
  }
  return true;
}

static uint32_t
prefix(Input *s, Position *pos, const Context *ctx, uint32_t depth) {
  uint32_t level = 0;
  while (level < depth && continuation(s, pos, ctx->levels[level])) {
    level++;
    if (pos->remaining || !line_stop(at(s, pos->pos))) continue;
    const uint8_t *quote = memchr(ctx->levels + level, 0, depth - level);
    return quote ? (uint32_t)(quote - ctx->levels) : depth;
  }
  return level;
}

static Position
margin_at(Input *s, uint32_t pos, const Context *ctx, Tokens *items) {
  Position margin = {.pos = pos};
  prefix(s, &margin, ctx, ctx->depth);
  if (items) quote_markers(s, items, pos, margin.pos, false);
  return margin;
}

typedef struct {
  Position margin, body;
  uint32_t depth;
  bool indented, lazy;
} Line;

static Line line_from(Input *s, Position margin) {
  Line line = {.margin = margin, .body = indent(s, margin, 4)};
  line.indented = line.body.column - margin.column >= 4;
  return line;
}

static Line line_after(Input *s, uint32_t eol, const Context *ctx) {
  Position margin = {.pos = next_line(s, eol)};
  uint32_t depth = prefix(s, &margin, ctx, ctx->depth);
  Line line = line_from(s, margin);
  line.depth = depth;
  line.lazy = depth < ctx->depth;
  return line;
}

static bool math_fence(Input *s, Line line, uint32_t end) {
  uint32_t pos = line.body.pos;
  return !line.indented && literal(s, pos, "$$") && spaces(s, pos + 2) == end;
}

static bool display_math(
  Input *s,
  uint32_t pos,
  uint32_t end,
  const Context *ctx,
  uint32_t depth
) {
  if (!literal(s, pos, "$$")) return false;
  uint32_t start = pos + 2, last = trim(s, start, end);
  if (start != last) {
    if (at(s, start) == '$') return false;
    for (uint32_t i = start; i + 1 < last; i++) {
      if (escape_at(s, i)) i++;
      else if (literal(s, i, "$$"))
        return i + 2 == last && spaces(s, start) < i;
    }
    return false;
  }
  bool content = false;
  while (newline(at(s, end))) {
    Position margin = {.pos = next_line(s, end)};
    if (prefix(s, &margin, ctx, depth) < depth) break;
    Line line = line_from(s, margin);
    end = line_end(s, line.body.pos);
    if (math_fence(s, line, end)) return content;
    content |= spaces(s, line.body.pos) < end;
  }
  return false;
}

static Kind block_start(
  Input *s,
  Line line,
  uint32_t end,
  bool in_paragraph,
  const Context *ctx
) {
  uint32_t body = line.body.pos;
  if (at(s, body) == '>') return QUOTE;
  if (atx(s, body)) return ATX;
  if (fence(s, body, end)) return FENCE;
  if (rule(s, body)) return BREAK;
  if (note_definition(s, body, end)) return FOOTNOTE;
  if (display_math(s, body, end, ctx, line.depth)) return DISPLAY;
  Marker m = marker(s, line.body);
  if (m.type) {
    bool at_list_margin = line.lazy && ctx->levels[line.depth];
    if (!in_paragraph || at_list_margin || (m.first && spaces(s, m.end) < end))
      return LIST;
    return BLANK;
  }
  unsigned type = html_start(s, body, end);
  return type && (!in_paragraph || type < 7) ? HTML : BLANK;
}

static uint32_t entity_end(Input *s, uint32_t pos) {
  uint32_t i = pos + 1;
  if (at(s, i) == '#') {
    i++;
    bool hex = fold(at(s, i)) == 'x';
    if (hex) i++;
    uint32_t first = i;
    while (
      digit(at(s, i)) || (hex && fold(at(s, i)) >= 'a' && fold(at(s, i)) <= 'f')
    )
      i++;
    if (i == first || i - first > (hex ? 6u : 7u)) return 0;
  } else {
    char name[32];
    unsigned n = 0;
    while (alnum(at(s, i))) {
      if (n + 1 == sizeof(name)) return 0;
      name[n++] = (char)at(s, i++);
    }
    name[n] = 0;
    size_t lo = 0, hi = COUNT(entities);
    while (lo < hi) {
      size_t mid = lo + (hi - lo) / 2;
      int order = strcmp(name, entities[mid]);
      if (!order) break;
      if (order < 0) hi = mid;
      else lo = mid + 1;
    }
    if (lo == hi) return 0;
  }
  return at(s, i) == ';' ? i + 1 : 0;
}

static bool email_local(int32_t c) {
  return alnum(c) || one_of(c, ".!#$%&'*+/=?^_`{|}~-");
}

static bool address(Input *s, uint32_t pos, bool cell) {
  uint32_t i = pos;
  while (email_local(at(s, i)) || (cell && escaped_pipe(s, i))) i++;
  if (i == pos || at(s, i) != '@') return false;
  do {
    uint32_t label = ++i;
    if (!alnum(at(s, i))) return false;
    while (alnum(at(s, i)) || at(s, i) == '-') i++;
    if (i - label > 63 || at(s, i - 1) == '-') return false;
  } while (at(s, i) == '.');
  return at(s, i) == '>';
}

static uint32_t
autolink(Input *s, uint32_t pos, uint32_t end, bool cell, Kind *kind) {
  uint32_t i = pos + 1;
  for (; i < end; i++) {
    int32_t c = at(s, i);
    if (c == '<' || c == '>' || space(c) || ascii_control(c)) break;
  }
  if (at(s, i) != '>') return 0;
  if (address(s, pos + 1, cell)) *kind = EMAIL_ADDRESS;
  else {
    uint32_t j = pos + 1;
    if (!alpha(at(s, j))) return 0;
    while (alnum(at(s, j)) || one_of(at(s, j), "+-.")) j++;
    if (j - pos < 3 || j - pos > 33 || at(s, j) != ':') return 0;
    *kind = URI;
  }
  return i + 1;
}

enum { LEFT = 1, RIGHT = 2, GLUED = 4 };
enum { TICK_WIDTHS = 8 };

typedef struct {
  uint32_t next, top;
  uint32_t bottoms[5][3];
} Pairing;

typedef struct {
  Scanner *scanner;
  const uint8_t *saved;
  Context *ctx;
  Index index;
  bool reindex, crowded, exceeded;
  uint32_t queued, counted, ordinal;

  Kind kind;
  uint32_t start, limit, trailing;
  // Mid-run cuts retain the preceding character and consumed delimiter count.
  int32_t before;
  uint32_t marks;
  uint32_t link_close;
  Tokens open;
  // The last backtick slot also covers wider runs.
  uint32_t unclosed[COUNT(html_forms) + TICK_WIDTHS];
  uint32_t *last_ticks, widest;
  uint32_t closing;
  Pairing pairing;
  uint32_t checked_host;
  uint32_t tick_math_from, checked_tick_math;
} Text;

static void begin_text(Text *text, Kind kind, uint32_t start, uint32_t limit) {
  if (!text) return;
  text->kind = kind;
  text->start = start;
  text->limit = limit;
  text->trailing = 0;
  text->before = -1;
  text->marks = 0;
  text->link_close = 0;
  text->open.size = 0;
  text->closing = NONE;
  text->pairing = (Pairing){0};
  text->checked_host = 0;
  text->tick_math_from = text->checked_tick_math = 0;
  memset(text->unclosed, 0xff, sizeof(text->unclosed));
  ts_free(text->last_ticks);
  text->last_ticks = NULL;
}

static bool referenced(Text *text, uint32_t index) {
  const uint8_t *matches = text->index.matches;
  if (matches) return matches[index / 8] & (1u << (index % 8));
  const State *state = &text->scanner->state;
  if (index >= state->limit) {
    text->reindex |= state->matches == PART;
    text->exceeded |= state->matches == CUT;
  }
  return matched(text->scanner, index);
}

static uint32_t raw_html(Input *s, uint32_t pos, Text *text) {
  uint32_t i = pos + 2, end = text->limit;
  unsigned form = html_form(s, pos, end);
  if (!form) return tag_end(s, pos, end);
  if (text->unclosed[form] != NONE) return 0;
  if (form == COMMENT) {
    i += 2;
    if (at(s, i) == '>' || exact(s, i, "->")) return 0;
  } else if (form == CDATA) i = pos + 9;
  else if (form == DECLARATION) {
    i = declaration_name(s, i, end);
    if (!any_space(at(s, i))) return 0;
  }
  const char *ending = html_forms[form].ending;
  uint32_t length = (uint32_t)strlen(ending);
  for (; i < end && length <= end - i; i++) {
    if (exact(s, i, ending)) return i + length;
    if (form == COMMENT && exact(s, i, "--")) return 0;
  }
  text->unclosed[form] = pos;
  return 0;
}

static unsigned flanking(int32_t c, int32_t before, int32_t after) {
  bool lp = unicode_punctuation(before), rp = unicode_punctuation(after);
  bool ls = unicode_space(before), rs = unicode_space(after);
  bool left = !rs && (!rp || ls || lp);
  bool right = !ls && (!lp || rs || rp);
  if (c == '_') {
    bool both = left && right;
    left = left && (!both || lp);
    right = right && (!both || rp);
  }
  return (left ? LEFT : 0) | (right ? RIGHT : 0);
}

static const Token *opened(const Tokens *open, uint32_t pos) {
  for (uint32_t i = open->size; i-- && open->data[i].close <= pos;) {
    const Token *t = &open->data[i];
    if (
      t->close == pos &&
      (t->kind == EM_OPEN || t->kind == STRONG_OPEN || t->kind == STRIKE_OPEN)
    )
      return t;
  }
  return NULL;
}

static bool pairs(int32_t c, Token open, Token close) {
  if (c == '~') return open.count == close.count;
  return (!(open.flags & RIGHT) && !(close.flags & LEFT)) ||
    open.count % 3 == 0 ||
    (open.count + close.count) % 3;
}

static Token *join(Token *first, int32_t c, unsigned width, bool closing) {
  static const Kind kinds[][2] = {
    {EM_OPEN, EM_CLOSE},
    {STRONG_OPEN, STRONG_CLOSE},
    {STRIKE_OPEN, STRIKE_CLOSE}
  };
  first->kind = kinds[c == '~' ? 2 : width - 1][closing];
  first->end = first->start + width;
  if (width == 2) first[1].kind = BLANK;
  return first;
}

static uint32_t matching_opener(
  Input *s,
  const Token *data,
  uint32_t top,
  uint32_t bottom,
  Token closer
) {
  int32_t c = at(s, closer.start);
  for (; top > bottom; top = data[top - 1].previous) {
    Token opener = data[top - 1];
    if (at(s, opener.start) == c && pairs(c, opener, closer)) return top;
  }
  return 0;
}

static void
pair_delimiters(Input *s, Tokens *items, Pairing *pairing, const Text *text) {
  if (items->failed) return;
  Token *data = items->data;
  for (uint32_t i = pairing->next; i < items->size; i++) {
    Token marks = data[i];
    if (!(marks.flags & (LEFT | RIGHT))) {
      if (marks.count) i += marks.count - 1;
      continue;
    }
    int32_t c = at(s, marks.start);
    uint32_t left = i, end = i + marks.count;
    if (c != '~' && marks.start == text->start) marks.count += text->marks;
    unsigned role = c == '~' ? 4 : 2 * (c == '_') + (marks.flags & LEFT);
    uint32_t *bottom = &pairing->bottoms[role][marks.count % 3];
    while ((marks.flags & RIGHT) && left < end) {
      const Token *known = opened(&text->open, data[left].start);
      unsigned width = c == '~' ? marks.count : 1;
      if (known) {
        pairing->top = 0;
        if (known->kind == STRONG_OPEN && end - left >= 2) width = 2;
      } else {
        uint32_t top = matching_opener(s, data, pairing->top, *bottom, marks);
        if (!top) {
          *bottom = i;
          break;
        }
        Token *opener = &data[top - 1];
        pairing->top = opener->previous;
        if (opener->rest >= 2 && end - left >= 2) width = 2;
        opener->rest -= width;
        if (opener->rest) pairing->top = top;
        join(opener + opener->rest, c, width, false)->close = data[left].start;
      }
      join(data + left, c, width, true);
      left += width;
    }
    if ((marks.flags & LEFT) && left < end) {
      data[left].flags = marks.flags;
      data[left].count = marks.count;
      data[left].rest = end - left;
      data[left].previous = pairing->top;
      pairing->top = left + 1;
    }
    i = end - 1;
  }
  pairing->next = items->size;
}

static uint32_t *unclosed_ticks(Text *text, uint32_t width) {
  if (width > TICK_WIDTHS) width = TICK_WIDTHS;
  return &text->unclosed[COUNT(html_forms) + width - 1];
}

static void index_ticks(Input *s, uint32_t pos, uint32_t widest, Text *text) {
  uint32_t *last = ts_calloc((size_t)widest + 1, sizeof(*last));
  if (!last) {
    s->failed = true;
    return;
  }
  text->last_ticks = last;
  text->widest = widest;
  for (uint32_t width = 1; width <= TICK_WIDTHS; width++)
    *unclosed_ticks(text, width) = pos;
  for (uint32_t i = text->limit; i > pos;) {
    if (at(s, --i) != '`') continue;
    uint32_t after = i + 1;
    while (i > pos && at(s, i - 1) == '`') i--;
    uint32_t escaped = i;
    while (escaped > pos && at(s, escaped - 1) == '\\') escaped--;
    uint32_t width = after - i - (i - escaped) % 2;
    uint32_t *unclosed = unclosed_ticks(text, width);
    if (last[width] && *unclosed == pos) *unclosed = after - width + 1;
    if (!last[after - i]) last[after - i] = i;
  }
}

static uint32_t
closing_ticks(Input *s, uint32_t open, uint32_t pos, Text *text) {
  uint32_t width = pos - open, end = text->limit, widest = 0;
  if (open >= *unclosed_ticks(text, width)) return NONE;
  const uint32_t *last = text->last_ticks;
  if (last && (width > text->widest || last[width] <= open)) return NONE;
  for (uint32_t i = next_ticks(s, pos, end); i < end;) {
    uint32_t after = run(s, i), length = after - i;
    if (length == width) return i;
    if (length > widest) widest = length;
    i = next_ticks(s, after, end);
  }
  if (widest && !last) index_ticks(s, pos, widest, text);
  return NONE;
}

static int32_t preceding(Input *s, const Text *text, uint32_t pos) {
  if (pos == text->start) return text->before;
  int32_t c = at(s, pos - 1);
  return c == QUOTE_MARKER ? ' ' : c;
}

static bool autolink_start(int32_t before) {
  return any_space(before) || one_of(before, "(*_~");
}

static bool in_url(int32_t c) {
  return !any_space(c) && c != '<';
}

static bool domain_char(int32_t c) {
  if (c < 128) return alnum(c) || c == '-';
  return in_ranges(
    c,
    domain_alphanumeric_ranges,
    COUNT(domain_alphanumeric_ranges)
  );
}

static uint32_t
bare_url(Input *s, uint32_t i, uint32_t end, uint32_t *checked) {
  uint32_t p;
  if (literal(s, i, "https://")) p = i + 8;
  else if (literal(s, i, "http://")) p = i + 7;
  else if (at(s, i) == 'w' && run(s, i) == i + 3 && at(s, i + 3) == '.')
    p = i + 4;
  else return 0;
  if (p < *checked) return 0;

  uint32_t stop = p, part = p, parts = 0, underscored = 0;
  bool valid = false, empty = false;
  for (; p < end; p++) {
    int32_t c = at(s, p);
    if (c == '.') {
      empty |= part == p;
      part = p + 1;
      parts++;
    } else if (c == '_') underscored = parts + 1;
    else if (!domain_char(c)) break;
    else {
      if (empty) {
        *checked = p;
        return 0;
      }
      stop = p + 1;
      valid = underscored < parts;
    }
  }
  *checked = stop;
  if (!valid) return 0;

  bool whole = stop == p;
  int64_t balance = 0;
  while (p < end && in_url(at(s, p))) {
    int32_t c = at(s, p++);
    if (c == '&') {
      uint32_t name = p;
      while (p < end && alnum(at(s, p))) p++;
      if (p > name && p < end && at(s, p) == ';') {
        p++;
        continue;
      }
    }
    balance += (c == '(') - (c == ')');
    if (c == ')' ? balance < 0 : one_of(c, "?!.,:*_~")) continue;
    if (!whole) return 0;
    stop = p;
  }
  return stop;
}

typedef struct {
  int32_t c;
  uint32_t start, end, token;
} Char;

typedef struct {
  Char *data;
  uint32_t size, capacity;
} Chars;

static bool
scheme(const Char *text, uint32_t pos, uint32_t end, const char *name) {
  for (; *name; name++, pos++)
    if (pos >= end || text[pos].c != *name) return false;
  return true;
}

static bool email_domain_char(int32_t c) {
  return alnum(c) || c == '-' || c == '_';
}

static uint32_t address_end(
  const Char *text,
  uint32_t start,
  uint32_t end,
  uint32_t *scanned,
  Kind *kind
) {
  bool xmpp = scheme(text, start, end, "xmpp:");
  bool mailto = scheme(text, start, end, "mailto:");
  uint32_t local = start + (xmpp ? 5 : mailto ? 7 : 0);
  if (local < *scanned) return 0;
  uint32_t i = local;
  while (i < end && (alnum(text[i].c) || one_of(text[i].c, ".+-_"))) i++;
  *scanned = i;
  if (i == local || i == end || text[i].c != '@') return 0;

  uint32_t host = ++i;
  bool dotted = false;
  for (; i < end; i++) {
    if (email_domain_char(text[i].c)) continue;
    if (
      text[i].c != '.' ||
      i == host ||
      i + 1 == end ||
      !email_domain_char(text[i + 1].c)
    )
      break;
    dotted = true;
  }
  if (!dotted || !alnum(text[i - 1].c)) return 0;
  if (xmpp && i < end && text[i].c == '/') {
    uint32_t resource = ++i;
    while (i < end && (alnum(text[i].c) || one_of(text[i].c, "@."))) i++;
    while (text[i - 1].c == '.') i--;
    if (i == resource) return 0;
  }
  *kind = xmpp || mailto ? URI : EMAIL_ADDRESS;
  return i;
}

static int32_t reference_char(Input *s, uint32_t start) {
  uint32_t i = start + 1;
  if (at(s, i) == '#') {
    uint32_t value = 0;
    bool hex = fold(at(s, ++i)) == 'x';
    if (hex) i++;
    for (; at(s, i) != ';'; i++) {
      int32_t c = fold(at(s, i));
      value =
        value * (hex ? 16 : 10) + (uint32_t)(digit(c) ? c - '0' : c - 'a' + 10);
    }
    return value < 128 ? (int32_t)value : 0;
  }
  static const struct {
    const char *name;
    int32_t c;
  } names[] = {
    {"commat;", '@'},
    {"period;", '.'},
    {"plus;", '+'},
    {"lowbar;", '_'},
    {"UnderBar;", '_'},
    {"colon;", ':'},
    {"sol;", '/'},
    {"fjlig;", 'f'},
    {"lpar;", '('},
    {"ast;", '*'},
    {"midast;", '*'},
    {"Tab;", '\t'},
    {"NewLine;", '\n'}
  };
  for (unsigned n = 0; n < COUNT(names); n++)
    if (exact(s, i, names[n].name)) return names[n].c;
  return 0;
}

static bool textual(Kind kind) {
  return kind == TEXT ||
    kind == BACKSLASH_ESCAPE ||
    kind == CHARACTER_REFERENCE;
}

static bool in_address(int32_t c) {
  return alnum(c) || one_of(c, ".+-_:/@");
}

static void copy(Tokens *tokens, Token token) {
  Token *t = push(tokens, token.kind, token.start, token.end);
  if (t) *t = token;
}

enum { PIPES = 1, ESCAPES = 2, REFERENCES = 4 };

static unsigned leaf_parts(Kind kind, const Text *text) {
  unsigned parts = text->kind == CELL ? PIPES : 0;
  switch (kind) {
    case MATH_TEXT:
    case DOCTYPE_NAME:
      return parts;
    case URI_TEXT:
    case FOOTNOTE_LABEL:
      return parts | REFERENCES;
    case ADDRESS_TEXT:
    case DESTINATION_TEXT:
    case LINK_LABEL:
    case LINK_TITLE:
    case INFO_STRING_TEXT:
      return parts | ESCAPES | REFERENCES;
    default:
      return 0;
  }
}

static uint32_t part_end(Input *s, uint32_t pos, unsigned parts) {
  int32_t c = at(s, pos);
  if (c == '&') return parts & REFERENCES ? entity_end(s, pos) : 0;
  if (c != '\\') return 0;
  if ((parts & PIPES) && at(s, pos + 1) == '|') return pos + 2;
  if (!(parts & ESCAPES) || !punctuation(at(s, pos + 1))) return 0;
  return pos + 2 + ((parts & PIPES) && escaped_pipe(s, pos + 1));
}

static Token value_piece(Input *s, Token value, uint32_t pos, unsigned parts) {
  if (pos > value.start && at(s, pos - 1) == QUOTE_MARKER) pos = spaces(s, pos);
  value.start = pos;
  for (uint32_t i = pos; i < value.end; i++) {
    int32_t c = at(s, i);
    if (c == QUOTE_MARKER) {
      uint32_t line = i;
      while (line > pos && !newline(at(s, line - 1))) line--;
      if (line == pos) return line_markers(s, i);
      value.end = line;
      break;
    }
    uint32_t end = part_end(s, i, parts);
    if (!end || end > value.end) continue;
    if (i > pos) value.end = i;
    else {
      value.kind = c == '&' ? CHARACTER_REFERENCE : BACKSLASH_ESCAPE;
      value.end = end;
    }
    break;
  }
  return value;
}

static void push_address(
  Input *s,
  const Text *text,
  Tokens *items,
  Kind kind,
  Kind leaf,
  uint32_t start,
  uint32_t end
) {
  Token whole = {.kind = leaf, .start = start, .end = end};
  Token first = value_piece(s, whole, start, leaf_parts(leaf, text));
  copy(items, first);
  Token *mark = push(items, kind, first.end, first.end);
  if (mark) mark->flags = GLUED;
  if (first.end < end) push_open(items, leaf, first.end, end, end);
  close_value(s, items, leaf, end);
}

static uint32_t resolve(Input *s, Tokens *items, uint32_t i, Chars *text) {
  text->size = 0;
  for (; i < items->size; i++) {
    Token t = items->data[i];
    if (!textual(t.kind)) break;
    for (uint32_t pos = t.start; pos < t.end;) {
      if (text->size == text->capacity) {
        Char *next = grow(text->data, &text->capacity, sizeof(Char));
        if (!next) {
          items->failed = true;
          return i;
        }
        text->data = next;
      }
      Char c = {.c = at(s, pos), .start = pos, .end = t.end, .token = i};
      if (t.kind == TEXT) c.end = pos + 1;
      else if (t.kind == BACKSLASH_ESCAPE) c.c = at(s, t.end - 1);
      else c.c = reference_char(s, t.start);
      text->data[text->size++] = c;
      pos = c.end;
    }
  }
  return i;
}

static void split_addresses(
  Input *s,
  const Text *context,
  const Token *tokens,
  const Chars *chars,
  Tokens *output
) {
  const Char *text = chars->data;
  uint32_t scanned = 0;
  for (uint32_t i = 0; i < chars->size;) {
    Token t = tokens[text[i].token];
    t.start = text[i].start;
    int32_t before = i ? text[i - 1].c : preceding(s, context, t.start);
    Kind kind;
    uint32_t stop = autolink_start(before)
      ? address_end(text, i, chars->size, &scanned, &kind)
      : 0;
    if (stop) {
      bool glued =
        before == text[i].c || (i && text[i - 1].end - text[i - 1].start > 1);
      uint32_t first = output->size, end = text[stop - 1].end;
      push_address(s, context, output, kind, ADDRESS_TEXT, t.start, end);
      if (glued && !output->failed) output->data[first].flags = GLUED;
      i = stop;
      continue;
    }
    t.end = text[i++].end;
    Token *last = output->size ? &output->data[output->size - 1] : NULL;
    if (last && last->kind == TEXT && t.kind == TEXT) last->end = t.end;
    else copy(output, t);
  }
}

static void
find_addresses(Input *s, const Text *context, Tokens *items, uint32_t first) {
  uint32_t link = context->link_close;
  Tokens output = {0};
  Chars text = {0};
  for (uint32_t i = first; i < items->size && !items->failed;) {
    Token t = items->data[i];
    if (t.kind == LINK_OPEN) link = t.close;
    if (t.start < link || !textual(t.kind)) {
      copy(&output, t);
      i++;
      continue;
    }
    i = resolve(s, items, i, &text);
    split_addresses(s, context, items->data, &text, &output);
  }
  ts_free(text.data);
  items->size = first;
  for (uint32_t i = 0; i < output.size; i++) copy(items, output.data[i]);
  if (output.failed) items->failed = true;
  ts_free(output.data);
}

static uint32_t label_slots(Input *s, uint32_t pos) {
  if (at(s, pos) != '[') return 0;
  return at(s, pos + 1) == '^' ? 2 : 1;
}

static uint32_t ordinal(Input *s, Text *text, uint32_t pos) {
  for (; text->counted < pos; text->counted++)
    text->ordinal += label_slots(s, text->counted);
  return text->ordinal;
}

static uint32_t note_reference(Input *s, Text *text, uint32_t pos) {
  uint32_t close = note_end(s, pos, text->limit, text->kind == CELL);
  if (!close || target_end(s, close + 1, text->limit)) return 0;
  return referenced(text, ordinal(s, text, pos) + 1) ? close : 0;
}

static uint32_t
link_end(Input *s, Text *text, const Token *bracket, uint32_t i) {
  uint32_t pos = i + 1, end = text->limit;
  uint32_t stop = target_end(s, pos, end);
  if (stop) return stop + 1;
  uint32_t label = 0;
  if (at(s, pos) == '[' && !note_reference(s, text, pos))
    label = label_end(s, pos, end, text->kind == CELL, NULL);
  if (bracket) {
    if (label > pos + 1) {
      if (!referenced(text, ordinal(s, text, pos))) return 0;
    } else {
      uint32_t start = bracket->start + (bracket->kind == IMAGE_OPEN);
      if (
        !referenced(text, bracket->count) ||
        label_end(s, start, end, text->kind == CELL, NULL) != i
      )
        return 0;
    }
  }
  return label ? label + 1 : pos;
}

static void
close_bracket(Input *s, Tokens *items, uint32_t i, uint32_t finish) {
  uint32_t pos = i + 1;
  push(items, LINK_CLOSE, i, pos);
  if (finish == pos) return;
  if (at(s, pos) == '(') {
    push_open(items, TARGET_OPEN, pos, pos + 1, finish - 1);
    emit_target(s, items, pos + 1, finish - 1);
    push(items, TARGET_CLOSE, finish - 1, finish);
  } else emit_value(s, items, OPEN_LABEL, pos, finish - 1);
}

static uint32_t hard_break_start(Input *s, uint32_t start, uint32_t end) {
  uint32_t last = end;
  while (last > start && at(s, last - 1) == ' ') last--;
  if (end - last >= 2) return last;
  return end > start && at(s, end - 1) == '\\' ? end - 1 : end;
}

static uint32_t break_line(
  Input *s,
  Tokens *items,
  uint32_t start,
  uint32_t end,
  const Text *text
) {
  uint32_t last = hard_break_start(s, start, end), next = next_line(s, end);
  bool escaped = at(s, last) == '\\';
  uint32_t stop = escaped ? last : trim(s, start, last);
  if (start < stop) push(items, TEXT, start, stop);
  Kind kind = last < end ? HARD_LINE_BREAK : SOFT_LINE_BREAK;
  if (next == text->limit) {
    if (kind == HARD_LINE_BREAK) push(items, kind, last, next);
    return next;
  }
  push(items, text->closing != NONE ? NEWLINE : kind, last, next);
  return spaces(s, margin_at(s, next, text->ctx, items).pos);
}

static bool overflows(const Tokens *items) {
  size_t size = 0;
  Kind last = BLANK;
  for (uint32_t i = 0; i < items->size; i++) {
    Kind kind = items->data[i].kind;
    if (kind == BLANK || (kind == TEXT && last == TEXT)) continue;
    size += kind == CHARACTER_REFERENCE ? 6 : 2;
    last = kind;
  }
  return size >= QUEUE_SIZE;
}

static uint32_t dollar_math_end(Input *s, uint32_t body, uint32_t limit) {
  if (
    body >= limit ||
    wide_space(at(s, body)) ||
    exact(s, body, "\\`") ||
    literal(s, body, "</span>")
  )
    return 0;
  uint32_t i = body;
  for (; i < limit && at(s, i) != '$'; i++) {
    if (line_stop(at(s, i)) || exact(s, i, "\\`$") || literal(s, i, "<span>$"))
      return 0;
    i += escape_at(s, i);
  }
  if (i >= limit || wide_space(at(s, i - 1))) return 0;
  int32_t after = i + 1 < limit ? at(s, i + 1) : -1;
  return digit(after) || after == '$' ? 0 : i + 1;
}

static uint32_t tick_math_end(Input *s, uint32_t body, Text *text) {
  const uint32_t limit = text->limit;
  if (body >= limit || body < text->checked_tick_math) return 0;
  uint32_t i = body;
  for (; i < limit && !line_stop(at(s, i)); i++) {
    if (escape_at(s, i)) i++;
    else if (at(s, i) == '`' && i + 1 < limit && at(s, i + 1) == '$')
      return spaces(s, body) < i ? i + 2 : 0;
  }
  text->tick_math_from = body;
  text->checked_tick_math = i;
  return 0;
}

static void push_math(
  Input *s,
  Tokens *items,
  uint32_t start,
  uint32_t end,
  uint32_t width
) {
  push_open(items, MATH_OPEN, start, start + width, end - width);
  push(items, MATH_TEXT, start + width, end - width);
  close_value(s, items, MATH_OPEN, end - width);
}

static Token construct_at(Input *s, uint32_t i, Text *text) {
  const uint32_t limit = text->limit;
  const bool cell = text->kind == CELL;
  Token t = {.kind = BLANK, .start = i, .end = i + 1};
  if (text->closing != NONE) {
    if (i == text->closing) {
      text->closing = NONE;
      t.kind = SPAN_CLOSE;
      t.end = run(s, i);
    } else if (cell && escaped_pipe(s, i)) {
      t.kind = BACKSLASH_ESCAPE;
      t.end++;
    } else {
      t.kind = CODE_TEXT;
      while (
        t.end < text->closing &&
        !newline(at(s, t.end)) &&
        !(cell && escaped_pipe(s, t.end))
      )
        t.end++;
    }
    return t;
  }
  int32_t c = at(s, i);
  switch (c) {
    case '$': {
      t.end = run(s, i);
      if (t.end != i + 1) break;
      uint32_t end = at(s, t.end) == '`' ? tick_math_end(s, t.end + 1, text)
                                         : dollar_math_end(s, t.end, limit);
      if (!end) break;
      t.kind = MATH_OPEN;
      t.end = end;
      break;
    }
    case '`':
      t.end = run(s, i);
      t.close = closing_ticks(s, i, t.end, text);
      if (t.close == NONE) break;
      t.kind = SPAN_OPEN;
      break;
    case '\\':
    case '&': {
      unsigned pipes = cell ? PIPES : 0;
      uint32_t end = part_end(s, i, pipes | ESCAPES | REFERENCES);
      if (!end) break;
      t.end = end;
      t.kind = c == '&' ? CHARACTER_REFERENCE : BACKSLASH_ESCAPE;
      break;
    }
    case '<': {
      uint32_t end = autolink(s, i, limit, cell, &t.kind);
      if (!end) {
        end = raw_html(s, i, text);
        if (!end) break;
        t.kind = HTML_TEXT;
        t.close = end - 1;
      }
      t.end = end;
      break;
    }
    case '*':
    case '_':
    case '~': {
      t.end = run(s, i);
      if (c == '~' && t.end - i > 2) break;
      t.flags =
        flanking(c, preceding(s, text, i), t.end < limit ? at(s, t.end) : -1);
      if (!t.flags) break;
      t.kind = TEXT;
      t.count = t.end - i;
      break;
    }
    case '!':
    case '[': {
      if (c == '!' && at(s, i + 1) != '[') break;
      uint32_t close = note_reference(s, text, i);
      if (close) {
        t.kind = NOTE_OPEN;
        t.end = close + 1;
        break;
      }
      t.end += c == '!';
      t.kind = c == '!' ? IMAGE_OPEN : LINK_OPEN;
      break;
    }
    default:
      break;
  }
  return t;
}

static bool inert(int32_t c) {
  return horizontal(c) ||
    digit(c) ||
    c > '~' ||
    (alpha(c) && fold(c) != 'h' && c != 'w');
}

static bool bracket_open(Kind kind) {
  return kind == LINK_OPEN || kind == IMAGE_OPEN;
}

typedef struct {
  Tokens pairs;
  uint32_t next, opener, close, link;
} Brackets;

static void match_brackets(
  Input *s,
  Text *text,
  Tokens *pairs,
  Token first,
  uint32_t limit
) {
  ordinal(s, text, first.start);
  Text probe = *text;
  probe.limit = limit;
  uint32_t i = first.start, top = 0, last_link = 0;
  pairs->size = 0;
  do {
    if (at(s, i) == ']') {
      Token *open = &pairs->data[top - 1];
      top = open->previous;
      uint32_t finish = open->kind == IMAGE_OPEN || open->start >= last_link
        ? link_end(s, &probe, open, i)
        : 0;
      if (finish) {
        open->close = i;
        open->end = finish;
        if (open->kind == LINK_OPEN) last_link = finish;
      }
      i = finish ? finish : i + 1;
      continue;
    }
    if (inert(at(s, i))) {
      i++;
      continue;
    }
    Token t = top ? construct_at(s, i, &probe) : first;
    i = t.end;
    if (bracket_open(t.kind)) {
      t.previous = top;
      t.count = ordinal(s, &probe, t.start);
      copy(pairs, t);
      if (pairs->failed) break;
      top = pairs->size;
    } else if (t.kind == SPAN_OPEN) i = run(s, t.close);
    else if (t.kind == URI || t.kind == EMAIL_ADDRESS) last_link = i;
  } while (top && i < limit && !s->failed);
  if (!text->last_ticks) ts_free(probe.last_ticks);
  text->reindex |= probe.reindex;
  text->exceeded |= probe.exceeded;
}

static uint32_t saved_close(const Text *text, uint32_t pos) {
  for (uint32_t i = text->open.size; i--;) {
    Token t = text->open.data[i];
    if (bracket_open(t.kind) && t.close >= pos) return t.close;
  }
  return text->limit;
}

static Token inline_token(Input *s, Text *text, Brackets *b, uint32_t i) {
  Token t = construct_at(s, i, text);
  if (bracket_open(t.kind)) {
    while (b->next < b->pairs.size && b->pairs.data[b->next].start < i)
      b->next++;
    if (b->next == b->pairs.size || b->pairs.data[b->next].start != i) {
      match_brackets(s, text, &b->pairs, t, b->close);
      b->next = 0;
      if (b->pairs.failed || s->failed) return t;
    }
    Token match = b->pairs.data[b->next++];
    if (match.close) {
      t.close = match.close;
      t.rest = match.end;
    } else t.kind = BLANK;
  } else if (
    t.kind == BLANK &&
    i >= b->link &&
    one_of(at(s, i), "hHw") &&
    autolink_start(preceding(s, text, i))
  ) {
    uint32_t end = bare_url(s, i, b->close, &text->checked_host);
    if (end) {
      t.kind = URI_TEXT;
      t.end = end;
    }
  } else if (t.kind == SPAN_OPEN) {
    if (t.close < b->close) text->closing = t.close;
    else t.kind = BLANK;
  } else if (t.end > b->close) {
    t.kind = BLANK;
    t.end = i + 1;
  }
  return t;
}

static uint32_t finish_link(Input *s, Text *text, Brackets *b, Tokens *items) {
  uint32_t finish, first = b->opener;
  if (first) {
    Pairing inner = {.next = first};
    pair_delimiters(s, items, &inner, text);
    Token open = items->data[first - 1];
    finish = open.rest;
    b->opener = open.previous;
  } else {
    pair_delimiters(s, items, &text->pairing, text);
    text->pairing.top = 0;
    finish = link_end(s, text, NULL, b->close);
  }
  close_bracket(s, items, b->close, finish);
  if (first) items->data[first - 1].count = items->size - (first - 1);
  b->close =
    b->opener ? items->data[b->opener - 1].close : saved_close(text, finish);
  return finish;
}

static void
add(Input *s, const Text *text, Tokens *items, Token t, Brackets *b) {
  if (bracket_open(t.kind)) {
    if (t.kind == IMAGE_OPEN) push(items, BANG, t.start, t.start + 1);
    else b->link = t.close;
    t.start = t.end - 1;
    t.previous = b->opener;
    copy(items, t);
    b->opener = items->size;
    b->close = t.close;
    return;
  }
  uint32_t first = items->size;
  if (t.kind == MATH_OPEN) {
    push_math(s, items, t.start, t.end, at(s, t.start + 1) == '`' ? 2 : 1);
    return;
  }
  if (t.kind == NOTE_OPEN) {
    note_label(s, items, t.start, t.end - 1);
    return;
  }
  if (t.kind == URI_TEXT) {
    push_address(s, text, items, URI, URI_TEXT, t.start, t.end);
    return;
  }
  if (t.kind == URI || t.kind == EMAIL_ADDRESS) {
    Kind leaf = t.kind == URI ? URI_TEXT : ADDRESS_TEXT;
    uint32_t close = t.end - 1;
    push_open(items, LT, t.start, t.start + 1, close);
    push_address(s, text, items, t.kind, leaf, t.start + 1, close);
    close_value(s, items, LT, close);
    return;
  }
  if (t.kind == TEXT)
    for (uint32_t i = t.start; i < t.end; i++) push(items, TEXT, i, i + 1);
  else push(items, t.kind, t.start, t.end);
  if (items->failed) return;
  Token *head = &items->data[first];
  head->close = t.close;
  head->flags = t.flags;
  head->count = t.count;
}

static uint32_t lex_text(Input *s, Tokens *items, uint32_t i, Text *text) {
  uint32_t first = items->size, start = i;
  uint32_t goal = QUEUE_SIZE / 2 + 1;
  uint32_t candidates = 0;
  Brackets brackets = {.close = saved_close(text, i), .link = text->link_close};
  int32_t referred = 0;
  while (i < text->limit && !items->failed) {
    int32_t c = at(s, i);
    if (
      items->size + candidates >= goal &&
      !brackets.opener &&
      !space(c) &&
      !referred &&
      !in_address(at(s, i - 1))
    ) {
      pair_delimiters(s, items, &text->pairing, text);
      goal = NONE;
      if (!text->pairing.top) {
        if (candidates) {
          if (start < i) push(items, TEXT, start, i);
          start = i;
          find_addresses(s, text, items, first);
          first = items->size;
          text->pairing = (Pairing){.next = first};
          candidates = 0;
        }
        if (overflows(items)) break;
        goal = items->size + items->size / 4;
      }
    }
    referred = 0;
    if (text->closing == NONE && inert(c)) {
      i++;
      continue;
    }
    if (newline(c)) {
      i = start = break_line(s, items, start, i, text);
      continue;
    }
    if (i == brackets.close) {
      if (start < i) push(items, TEXT, start, i);
      i = start = finish_link(s, text, &brackets, items);
      if (goal == NONE) goal = 0;
      continue;
    }
    Token t = inline_token(s, text, &brackets, i);
    if (brackets.pairs.failed || s->failed) break;
    i = t.end;
    if (t.kind == BLANK) {
      candidates += c == '@';
      continue;
    }
    if (t.kind == CHARACTER_REFERENCE) referred = reference_char(s, t.start);
    candidates += referred == '@' || at(s, i - 1) == '@';
    if (start < t.start) push(items, TEXT, start, t.start);
    start = i;
    add(s, text, items, t, &brackets);
    if (goal == NONE && t.flags & RIGHT) goal = 0;
  }
  if (brackets.pairs.failed) items->failed = true;
  ts_free(brackets.pairs.data);
  if (start < i) push(items, TEXT, start, i);
  pair_delimiters(s, items, &text->pairing, text);
  if (candidates) find_addresses(s, text, items, first);
  return i;
}

static bool separable(const Text *text, Token last, Token next, bool line) {
  if (text->kind == DELIMITERS) return last.kind == PIPE;
  if (line) return next.kind != BLOCK_QUOTE_MARKER;
  if (text->kind == PARAGRAPH && last.start >= text->limit) return true;
  if (next.flags & GLUED) return false;
  switch (last.kind) {
    case CONTINUED_QUOTE:
    case EM_OPEN:
    case STRONG_OPEN:
    case STRIKE_OPEN:
    case LINK_OPEN:
    case IMAGE_OPEN:
    case TEXT:
    case BACKSLASH_ESCAPE:
    case CHARACTER_REFERENCE:
    case HTML_TEXT:
    case CODE_TEXT:
    case SPAN_CLOSE:
    case MATH_CLOSE:
    case STRONG_CLOSE:
    case STRIKE_CLOSE:
    case EM_CLOSE:
    case LINK_LABEL:
    case DESTINATION_TEXT:
    case GT:
    case LINK_TITLE:
    case TARGET_CLOSE:
      return true;
    case CLOSE_LABEL:
      return next.kind != COLON;
    case LINK_CLOSE:
      return next.kind != TARGET_OPEN && next.kind != OPEN_LABEL;
    case END:
      return next.kind != PIPE && next.kind != GT;
    default:
      return false;
  }
}

static uint32_t put_open(
  Scanner *scanner,
  const Tokens *tokens,
  uint32_t count,
  uint32_t cut,
  uint32_t end
) {
  for (uint32_t i = 0; i < count; i++) {
    const Token *t = &tokens->data[i];
    if (t->close < cut) continue;
    // A cut cannot precede a zero-width address end.
    if (t->close == cut && (t->kind == URI_TEXT || t->kind == ADDRESS_TEXT))
      continue;
    if (!unused(scanner)) break;
    put(scanner, t->kind);
    put(scanner, end - t->close);
    end = t->close;
  }
  return end;
}

typedef struct {
  uint32_t used, end, next;
  uint16_t size;
  Html html;
} Cut;

static uint32_t run_start(Input *s, const Tokens *items, Cut cut) {
  uint32_t pos = cut.end;
  int32_t c = at(s, pos);
  if (!one_of(c, "*_")) return pos;
  for (uint32_t i = cut.used; i--;) {
    Token t = items->data[i];
    if (t.kind == BACKSLASH_ESCAPE) break;
    while (pos > t.start && at(s, pos - 1) == c) pos--;
    if (pos > t.start) break;
  }
  return pos;
}

static bool save(Input *s, const Tokens *items, Cut cut, const Text *text) {
  Scanner *scanner = text->scanner;
  uint32_t unclosed = 0;
  for (unsigned i = 0; i < COUNT(text->unclosed); i++)
    if (text->unclosed[i] <= cut.end) unclosed |= 1u << i;
  uint32_t first = run_start(s, items, cut);
  bool leading = text->kind == PARAGRAPH && cut.end <= text->start;
  put(scanner, leading ? CONTINUED_QUOTE : text->kind);
  put(scanner, (uint32_t)(preceding(s, text, first) + 1));
  put(scanner, cut.end - first + (first == text->start ? text->marks : 0));
  uint32_t limit = cut.end > text->limit ? cut.end : text->limit;
  uint32_t start = leading || text->kind == TASK ? text->start : cut.next;
  put(scanner, (start < limit ? start : limit) - cut.end);
  put(scanner, limit - cut.end);
  if (text->kind == PARAGRAPH)
    put(scanner, text->limit + text->trailing - limit);
  put(scanner, unclosed);
  bool checked =
    text->tick_math_from <= cut.end && text->checked_tick_math > cut.end;
  put(scanner, checked ? text->checked_tick_math - cut.end : 0);
  limit = put_open(scanner, &text->open, text->open.size, cut.end, limit);
  put_open(scanner, items, cut.used, cut.end, limit);
  return unused(scanner);
}

static void restore(Text *text) {
  Scanner *scanner = text->scanner;
  State *state = &scanner->state;
  const uint8_t *bytes = text->saved;
  unsigned offset = 0;
  Kind kind = (Kind)get(bytes, &offset);
  int32_t before = (int32_t)get(bytes, &offset) - 1;
  uint32_t marks = get(bytes, &offset);
  uint32_t start = get(bytes, &offset);
  begin_text(text, kind, start, get(bytes, &offset));
  if (kind == PARAGRAPH || kind == CONTINUED_QUOTE)
    text->trailing = get(bytes, &offset);
  text->before = before;
  text->marks = marks;
  uint32_t unclosed = get(bytes, &offset);
  for (unsigned i = 0; i < COUNT(text->unclosed); i++)
    if (unclosed & (1u << i)) text->unclosed[i] = 0;
  text->checked_tick_math = get(bytes, &offset);
  uint32_t close = text->limit;
  while (offset < state->saved) {
    Kind construct = (Kind)get(bytes, &offset);
    close -= get(bytes, &offset);
    if (construct == LINK_OPEN) text->link_close = close;
    push_open(&text->open, construct, 0, 0, close);
  }
  state->saved = 0;
}

static void put_reference(Input *s, Scanner *scanner, Token t, uint32_t skip) {
  Kind prefix = CHARACTER_REFERENCE;
  uint32_t pos = t.start + 1;
  if (at(s, pos) == '#') {
    prefix = DECIMAL_REFERENCE;
    int32_t c = at(s, ++pos);
    if (fold(c) == 'x') {
      prefix = c == 'x' ? LOWER_HEX_REFERENCE : UPPER_HEX_REFERENCE;
      pos++;
    }
  }
  put_token(scanner, prefix, skip, pos - t.start);
  put_token(
    scanner,
    prefix == CHARACTER_REFERENCE ? REFERENCE_NAME : REFERENCE_DIGITS,
    0,
    t.end - pos - 1
  );
  put_token(scanner, SEMICOLON, 0, 1);
}

static Token
html_token(Html *html, uint8_t mode, Kind kind, uint32_t start, uint32_t end) {
  html->mode = mode;
  return (Token){.kind = kind, .start = start, .end = end};
}

static unsigned
html_opener(Input *s, uint32_t pos, uint32_t end, bool literal_body) {
  if (at(s, pos) != '<' || pos + 1 >= end) return H_DATA;
  if (literal_body && !raw_end(s, pos)) return H_DATA;
  int32_t c = at(s, pos + 1);
  if (alpha(c)) return H_START_TAG;
  if (c == '/' && pos + 2 < end && alpha(at(s, pos + 2))) return H_END_TAG;
  return html_form(s, pos, end);
}

static uint32_t html_margin(Input *s, uint32_t pos, const Text *text) {
  Position margin = margin_at(s, pos, text->ctx, NULL);
  return text->kind == HTML ? rest_start(margin) : spaces(s, margin.pos);
}

static Token tag_token(
  Input *s,
  Html *html,
  Kind kind,
  uint32_t start,
  uint32_t stop,
  uint32_t end
) {
  uint32_t pos = any_whitespace(s, stop, end);
  int32_t c = pos < end ? at(s, pos) : -1;
  if (kind == ATTRIBUTE_NAME && c == '=')
    return html_token(
      html,
      H_EQUALS,
      ATTRIBUTE_NAME_BEFORE_EQUALS,
      start,
      stop
    );
  if (kind == EQUALS) {
    if (one_of(c, "\"'") || bare_value(c))
      return html_token(html, H_VALUE, EQUALS, start, stop);
    kind = EQUALS_WITHOUT_VALUE;
  }
  bool continues = c == '>' ||
    (!html->closing &&
      ((pos > stop && html_name_start(c, true)) ||
        (c == '/' && pos + 1 < end && at(s, pos + 1) == '>')));
  return html_token(html, continues ? H_TAG : H_STOP, kind, start, stop);
}

static Token
html_body(Input *s, Html *html, uint32_t pos, uint32_t end, const Text *text) {
  unsigned form = html->mode >= COMMENT && html->mode <= CDATA ? html->mode : 0;
  Kind kind = html->mode == H_DATA ? HTML_TEXT : ATTRIBUTE_TEXT;
  if (form) kind = html_forms[form].body;
  if (html->mode == H_PUBLIC_IDENTIFIER || html->mode == H_SYSTEM_IDENTIFIER) {
    form = DECLARATION;
    kind = DOCTYPE_IDENTIFIER_TEXT;
  }
  unsigned parts = text->kind == CELL ? PIPES : 0;
  if (!form && (html->mode != H_DATA || !html->literal)) parts |= REFERENCES;
  uint32_t i = pos;
  while (i < end) {
    int32_t c = at(s, i);
    if (newline(c)) {
      if (html->mode == H_DATA || html->mode == H_BARE) break;
      i = next_line(s, i);
      if (i < end && html_margin(s, i, text) != i) break;
      continue;
    }
    if (html->quote && c == html->quote) break;
    uint32_t part = part_end(s, i, parts);
    if (part) {
      if (i != pos) break;
      kind = c == '&' ? CHARACTER_REFERENCE : BACKSLASH_ESCAPE;
      i = part;
      break;
    }
    if (form) {
      const char *ending = html_forms[form].ending;
      if (exact(s, i, ending)) {
        if (i != pos) break;
        html->quote = 0;
        return html_token(
          html,
          H_DATA,
          form == COMMENT ? COMMENT_CLOSE : GT,
          pos,
          i + (uint32_t)strlen(ending)
        );
      }
      i++;
      continue;
    }
    if (html->mode == H_BARE && !bare_value(c)) break;
    if (
      i != pos &&
      html->mode == H_DATA &&
      html_opener(s, i, end, html->literal) != H_DATA
    )
      break;
    i++;
  }
  if (html->mode == H_BARE && (i == end || !bare_value(at(s, i))))
    return tag_token(s, html, kind, pos, i, end);
  return html_token(html, html->mode, kind, pos, i);
}

static Token
html_piece(Input *s, Html *html, uint32_t pos, uint32_t end, const Text *text) {
  if (newline(preceding(s, text, pos))) {
    uint32_t body = html_margin(s, pos, text);
    if (body > pos)
      return html_token(html, html->mode, HTML_GAP_SPACE, pos, body);
  }
  if (html->mode >= H_TAG && html->mode <= H_DOCTYPE_END && !html->quote) {
    bool doctype = html->mode >= H_DOCTYPE_NAME;
    uint32_t start = pos;
    while (pos < end && (doctype ? ascii_space : any_space)(at(s, pos))) pos++;
    bool after_name = html->mode == H_DOCTYPE_EXTERNAL && start < pos;
    if (pos == end || (after_name && at(s, pos) == '\\'))
      return html_token(html, html->mode, HTML_GAP_SPACE, start, pos);
    if (at(s, pos) == QUOTE_MARKER) return line_markers(s, pos);
  }
  uint32_t i = pos;
  int32_t c = at(s, pos);
  Kind quote = c == '"' ? DOUBLE_QUOTE : SINGLE_QUOTE;
  switch (html->mode) {
    case H_DATA:
      if (newline(c))
        return html_token(html, H_DATA, HTML_GAP_SPACE, pos, next_line(s, pos));
      switch (html_opener(s, pos, end, html->literal)) {
        case H_START_TAG:
          return html_token(html, H_NAME, LT, pos, pos + 1);
        case H_END_TAG:
          html->closing = true;
          return html_token(html, H_NAME, LT, pos, pos + 2);
        case COMMENT:
          return html_token(html, COMMENT, COMMENT_OPEN, pos, pos + 4);
        case INSTRUCTION:
          return html_token(html, H_TARGET, LT, pos, pos + 2);
        case DECLARATION:
          return html_token(html, H_KEYWORD, LT, pos, pos + 2);
        case CDATA:
          return html_token(html, H_CDATA, LT, pos, pos + 3);
        default:
          break;
      }
      break;
    case H_NAME:
      i = html_name(s, pos, false);
      html->literal = text->kind == HTML &&
        !html->closing &&
        ((i - pos == 6 && literal(s, pos, "script")) ||
          (i - pos == 5 && literal(s, pos, "style")));
      return tag_token(s, html, TAG_NAME, pos, i, end);
    case H_TAG:
      if (c == '>' || c == '/') {
        html->closing = false;
        return html_token(html, H_DATA, GT, pos, pos + 1 + (c == '/'));
      }
      i = html_name(s, pos, true);
      return tag_token(s, html, ATTRIBUTE_NAME, pos, i, end);
    case H_EQUALS:
      return tag_token(s, html, EQUALS, pos, pos + 1, end);
    case H_VALUE:
      if (one_of(c, "\"'")) {
        html->quote = (uint8_t)c;
        return html_token(html, H_QUOTED, quote, pos, pos + 1);
      }
      html->mode = H_BARE;
      break;
    case H_QUOTED:
      if (c != html->quote) break;
      html->quote = 0;
      return tag_token(s, html, quote, pos, pos + 1, end);
    case H_KEYWORD:
      i = declaration_name(s, pos, end);
      if (i - pos == 7 && exact(s, pos, "DOCTYPE"))
        return html_token(html, H_DOCTYPE_NAME, DOCTYPE_KEYWORD, pos, i);
      return html_token(html, H_DECLARATION_BODY, DECLARATION_KEYWORD, pos, i);
    case H_INSTRUCTION_BODY:
      html->mode = INSTRUCTION;
      break;
    case H_DECLARATION_BODY:
    case H_DOCTYPE_END:
      html->mode = DECLARATION;
      break;
    case H_DOCTYPE_NAME:
      while (i < end && !ascii_space(at(s, i)) && at(s, i) != '>') i++;
      if (i != pos) {
        Token name = {.kind = DOCTYPE_NAME, .start = pos, .end = i};
        name = value_piece(s, name, pos, leaf_parts(DOCTYPE_NAME, text));
        html->mode = name.end < i ? H_DOCTYPE_NAME : H_DOCTYPE_EXTERNAL;
        return name;
      }
      html->mode = DECLARATION;
      break;
    case H_DOCTYPE_EXTERNAL:
      i = pos + 6;
      if (i <= end && literal(s, pos, "public"))
        return html_token(html, H_PUBLIC_IDENTIFIER, DOCTYPE_PUBLIC, pos, i);
      if (i <= end && literal(s, pos, "system"))
        return html_token(html, H_SYSTEM_IDENTIFIER, DOCTYPE_SYSTEM, pos, i);
      html->mode = DECLARATION;
      break;
    case H_PUBLIC_IDENTIFIER:
    case H_SYSTEM_IDENTIFIER:
      if (html->quote && c != html->quote) break;
      if (!one_of(c, "\"'")) {
        html->mode = DECLARATION;
        break;
      }
      if (html->quote) {
        html->mode = html->mode == H_PUBLIC_IDENTIFIER ? H_SYSTEM_IDENTIFIER
                                                       : H_DOCTYPE_END;
        html->quote = 0;
      } else html->quote = (uint8_t)c;
      return html_token(html, html->mode, quote, pos, pos + 1);
    case H_CDATA:
      return html_token(html, H_BRACKET, CDATA_KEYWORD, pos, pos + 5);
    case H_BRACKET:
      return html_token(html, CDATA, OPEN_LABEL, pos, pos + 1);
    case H_TARGET:
      while (i < end && xml_name_char(at(s, i), i == pos)) i++;
      if (i != pos)
        return html_token(html, H_INSTRUCTION_BODY, PROCESSING_TARGET, pos, i);
      html->mode = INSTRUCTION;
      break;
    default:
      break;
  }
  return html_body(s, html, pos, end, text);
}

static void put_markers(
  Input *s,
  Scanner *scanner,
  Kind kind,
  uint32_t pos,
  uint32_t last
) {
  uint32_t count = 1;
  for (; pos < last; pos++) count += at(s, pos) == QUOTE_MARKER;
  if (kind == CONTINUED_QUOTE) count *= 2;
  for (; count > 126; count -= 126) put_token(scanner, kind, 0, 126);
  put_token(scanner, kind, 0, count);
}

static void put_html_gap(
  Input *s,
  Scanner *scanner,
  uint32_t pos,
  uint32_t end,
  bool last
) {
  uint32_t margin = end;
  while (margin > pos && at(s, margin - 1) != QUOTE_MARKER) margin--;
  if (margin > pos)
    put_markers(s, scanner, BLOCK_QUOTE_MARKER, pos, margin - 1);
  pos = margin;
  while (last && end > pos && !newline(at(s, end - 1))) end--;
  if (pos < end) put_token(scanner, HTML_GAP_SPACE, 0, end - pos);
}

static void put_markup(Input *s, Scanner *scanner, Token t, uint32_t skip) {
  static const Kind parts[] = {
    ['<'] = LT,
    ['>'] = GT,
    ['/'] = SLASH,
    ['!'] = BANG,
    ['?'] = QUESTION,
    ['['] = OPEN_LABEL,
    [']'] = CLOSE_LABEL
  };
  for (uint32_t i = t.start; i < t.end; i++) {
    uint32_t c = (uint32_t)at(s, i);
    if (c >= COUNT(parts) || !parts[c]) {
      s->failed = true;
      return;
    }
    put_token(scanner, parts[c], i == t.start ? skip : 0, 1);
  }
}

static void
put_piece(Input *s, Scanner *scanner, Token t, uint32_t pos, bool last) {
  uint32_t skip = t.start - pos, length = t.end - t.start;
  if (t.kind == CHARACTER_REFERENCE) put_reference(s, scanner, t, skip);
  else if (t.kind == BLOCK_QUOTE_MARKER || t.kind == CONTINUED_QUOTE)
    put_markers(s, scanner, t.kind, pos, t.end - 1);
  else if (t.kind == HTML_GAP_SPACE) put_html_gap(s, scanner, pos, t.end, last);
  else if ((t.kind == LT || t.kind == GT) && length > 1)
    put_markup(s, scanner, t, skip);
  else put_token(scanner, t.kind, skip, length);
}

static bool piece_separable(Kind whole, Html html, Token t) {
  if (whole != HTML_TEXT) return t.kind != BLOCK_QUOTE_MARKER;
  switch (html.mode) {
    case H_NAME:
    case H_KEYWORD:
    case H_CDATA:
    case H_BRACKET:
    case H_TARGET:
      return false;
    default:
      return true;
  }
}

static bool reducible(const State *state) {
  return state->matches != CUT &&
    state->references > MIN_TABLE &&
    (!state->least || state->bracket >= LEAST_LIMIT);
}

static bool enqueue(Input *s, const Tokens *items, size_t room, Text *text) {
  Scanner *scanner = text->scanner;
  State *state = &scanner->state;
  if (!items->size) return true;
  // Each token needs at least two bytes.
  Cut cuts[QUEUE_SIZE / 2 + 1];
  uint32_t count = 0, pos = text->queued, i = 0;
  Html html = state->html;
  if (state->pending)
    cuts[count++] = (Cut){
      .end = pos,
      .next = items->data->start,
      .size = state->pending,
      .html = html
    };
  bool line = false;
  while (i < items->size) {
    Token t = items->data[i++];
    if (t.kind == BLANK) continue;
    while (t.kind == TEXT && i < items->size && items->data[i].kind == TEXT)
      t.end = items->data[i++].end;
    Token whole = t;
    uint32_t from = pos > t.start ? pos : t.start;
    unsigned parts = leaf_parts(t.kind, text);
    if (t.kind == HTML_TEXT) t = html_piece(s, &html, from, t.end, text);
    else if (parts) {
      t = value_piece(s, t, from, parts);
      if (t.start == t.end) continue;
    }
    bool inside = t.end < whole.end;
    put_piece(s, scanner, t, pos, !inside);
    if (html.mode == H_STOP) {
      put_token(scanner, HTML_STOP, 0, 0);
      html = (Html){0};
      uint32_t after = padding(s, t.end);
      inside = after < whole.end;
      if (inside && newline(at(s, after))) {
        uint32_t next = next_line(s, after);
        put_token(scanner, HTML_GAP_SPACE, 0, next - t.end);
        t.end = next;
        inside = next < whole.end;
      }
    }
    if (!unused(scanner)) break;
    pos = t.end;
    line = t.kind == SOFT_LINE_BREAK ||
      t.kind == HARD_LINE_BREAK ||
      (line && t.kind == BLOCK_QUOTE_MARKER);
    uint32_t next = i;
    while (next < items->size && items->data[next].kind == BLANK) next++;
    if (
      inside
        ? piece_separable(whole.kind, html, t)
        : next < items->size && separable(text, whole, items->data[next], line)
    )
      cuts[count++] = (Cut){
        .used = i,
        .end = pos,
        .next = inside ? pos : items->data[next].start,
        .size = state->pending,
        .html = html
      };
    if (inside) i--;
  }
  if (unused(scanner) >= room) {
    state->html = html;
    text->queued = pos;
    return true;
  }
  uint32_t open = 0;
  while (count--) {
    Cut cut = cuts[count];
    state->pending = cut.size;
    while (open < text->open.size && text->open.data[open].close > cut.end)
      open++;
    if (unused(scanner) <= 2 * open || !save(s, items, cut, text)) continue;
    state->html = cut.html;
    state->saved = state->pending - cut.size;
    state->pending = cut.size;
    text->queued = cut.end;
    return false;
  }
  text->exceeded = true;
  text->crowded |= reducible(state);
  return false;
}

static uint32_t after_pipe(Input *s, Tokens *items, uint32_t pos) {
  push(items, PIPE, pos, pos + 1);
  return spaces(s, pos + 1);
}

static uint32_t cell_end(Input *s, uint32_t pos) {
  uint32_t i = pos;
  while (!line_stop(at(s, i)) && (at(s, i) != '|' || at(s, i - 1) == '\\')) i++;
  return i;
}

static uint32_t
cells(Input *s, uint32_t pos, uint32_t end, bool delimiter, Tokens *items) {
  uint32_t count = 0;
  if (at(s, pos) == '|') pos = after_pipe(s, items, pos);
  else pos = spaces(s, pos);
  for (; pos < end; count++) {
    if (items && items->size >= QUEUE_SIZE) break;
    uint32_t stop = cell_end(s, pos);
    if (delimiter) {
      uint32_t first = pos + (at(s, pos) == ':');
      if (at(s, first) != '-') return 0;
      uint32_t last = run(s, first);
      uint32_t after = last + (at(s, last) == ':');
      if (spaces(s, after) != stop) return 0;
      if (first > pos) push(items, COLON, pos, first);
      push(items, TABLE_DELIMITER, first, last);
      if (after > last) push(items, COLON, last, after);
    }
    pos = stop < end ? after_pipe(s, items, stop) : end;
  }
  return count;
}

static void begin_cell(Input *s, uint32_t pos, Text *text) {
  begin_text(text, CELL, pos, trim(s, pos, cell_end(s, pos)));
}

enum { CELL_ROOM = 12 };

static void lex_cells(Input *s, Tokens *items, uint32_t pos, Text *text) {
  while (lex_text(s, items, pos, text) == text->limit) {
    uint32_t stop = spaces(s, text->limit);
    if (at(s, stop) != '|') return;
    push(items, END, text->limit, text->limit);
    pos = after_pipe(s, items, stop);
    if (line_stop(at(s, pos))) return;
    push(items, CELL, pos, pos);
    if (!enqueue(s, items, CELL_ROOM, text)) return;
    items->size = 0;
    begin_cell(s, pos, text);
  }
}

static Block row(Input *s, Kind kind, uint32_t pos, Tokens *items, Text *text) {
  Block b = {.kind = kind, .end = line_end(s, pos), .cell = true};
  if (!items) return b;
  if (at(s, pos) == '|') pos = after_pipe(s, items, pos);
  if (pos == b.end) return b;
  push(items, CELL, pos, pos);
  begin_cell(s, pos, text);
  lex_cells(s, items, pos, text);
  return b;
}

static bool underline(Input *s, uint32_t pos, uint32_t end) {
  return one_of(at(s, pos), "=-") && spaces(s, run(s, pos)) == end;
}

static bool table_start(Input *s, uint32_t body, uint32_t end, Context *ctx) {
  if (ctx->tableless || at(s, end) < 0) return false;
  Line line = line_after(s, end, ctx);
  uint32_t p = line.body.pos;
  if (line.lazy || line.indented || !one_of(at(s, p), "-|:")) return false;
  uint32_t last = line_end(s, p), n = cells(s, p, trim(s, p, last), true, NULL);
  if (
    !n ||
    underline(s, p, last) ||
    block_start(s, line, last, true, ctx) != BLANK
  )
    return false;
  ctx->tableless = n != cells(s, body, trim(s, body, end), false, NULL);
  return !ctx->tableless;
}

static ParagraphLine
paragraph_line(Input *s, uint32_t eol, Context *ctx, bool allow_setext) {
  if (!newline(at(s, eol))) return (ParagraphLine){0};
  Line line = line_after(s, eol, ctx);
  uint32_t p = spaces(s, line.body.pos), end = line_end(s, p);
  if (p == end) return (ParagraphLine){0};
  if (!line.indented) {
    if (allow_setext && !line.lazy && underline(s, p, end))
      return (ParagraphLine){.kind = SETEXT};
    Kind kind = block_start(s, line, end, true, ctx);
    if (kind != BLANK) return (ParagraphLine){.kind = line.lazy ? BLANK : kind};
  }
  if (table_start(s, p, end, ctx)) return (ParagraphLine){.kind = TABLE};
  return (ParagraphLine){.body = p, .end = end, .kind = PARAGRAPH};
}

static ParagraphLine following_line(Input *s, uint32_t eol, Lines *lines) {
  if (padding(s, lines->body) == eol) lines->heading = false;
  ParagraphLine line = paragraph_line(s, eol, lines->ctx, lines->heading);
  lines->body = line.body;
  return line;
}

static Kind last_line(Input *s, uint32_t body, uint32_t *end, Context *ctx) {
  Lines lines = {.ctx = ctx, .body = body, .heading = !ctx->task};
  for (;;) {
    ParagraphLine line = following_line(s, *end, &lines);
    if (line.kind != PARAGRAPH) return line.kind;
    *end = line.end;
  }
}

static void lex_paragraph(Input *s, Tokens *items, uint32_t pos, Text *text) {
  if (lex_text(s, items, pos, text) < text->limit || !text->trailing) return;
  uint32_t end = text->limit + text->trailing;
  quote_markers(s, items, text->limit, end, false);
  push(items, END, end, end);
}

static Block paragraph_text(
  Input *s,
  uint32_t pos,
  uint32_t end,
  bool before_math,
  Context *ctx,
  Tokens *items,
  Text *text
) {
  uint32_t last = trim_whitespace(s, pos, end), limit = last;
  while (limit > pos && at(s, limit - 1) == QUOTE_MARKER)
    limit = trim_whitespace(s, pos, limit - 1);
  if (pos == limit) last = trim(s, pos, end);
  else if (before_math && hard_break_start(s, pos, end) < end) {
    end = next_line(s, end);
    limit = last = end;
    ctx->matched = 0;
  }
  Kind kind = opening(items, PARAGRAPH, pos);
  ctx->next.pos = end - last;
  if (items) {
    begin_text(text, PARAGRAPH, pos, limit);
    text->trailing = last - limit;
    lex_paragraph(s, items, pos, text);
  }
  return boundary(kind, last);
}

static uint32_t lex_heading(
  Input *s,
  Kind kind,
  uint32_t pos,
  uint32_t limit,
  const Context *ctx,
  Tokens *items,
  Text *text
) {
  if (items && lex_text(s, items, pos, text) < limit) return limit;
  uint32_t next = spaces(s, limit), end = line_end(s, next);
  if (kind == SETEXT) {
    next = spaces(s, margin_at(s, next_line(s, end), ctx, items).pos);
    end = line_end(s, next);
    push(items, SETEXT_UNDERLINE, next, trim(s, next, end));
    return end;
  }
  if (next < end) {
    uint32_t last = trim(s, next, end);
    push(items, ATX_MARKER, next, last);
    push(items, END, last, last);
  }
  return end;
}

static uint32_t task_close(Input *s, uint32_t pos, uint32_t end) {
  if (at(s, pos) != '[') return 0;
  int32_t mark = at(s, pos + 1);
  uint32_t close = pos + 2;
  if (newline(mark)) {
    if (next_line(s, pos + 1) != close) return 0;
    close = whitespace(s, close, end);
  } else if (!any_space(mark) && fold(mark) != 'x') return 0;
  if (close + 1 >= end || at(s, close) != ']') return 0;
  return any_space(at(s, close + 1)) ? close : 0;
}

static void emit_task(Input *s, Tokens *items, uint32_t pos, uint32_t close) {
  Kind mark = fold(at(s, pos + 1)) == 'x' ? TASK_CHECKED : TASK_UNCHECKED;
  push(items, OPEN_LABEL, pos, pos + 1);
  push(items, mark, pos + 1, pos + 2);
  quote_markers(s, items, pos + 2, close, false);
  push(items, CLOSE_LABEL, close, close + 1);
}

static void enter_items(Input *s, Position *margin, Context *ctx) {
  while (ctx->matched < ctx->depth - ctx->between) {
    uint8_t frame = ctx->levels[ctx->matched];
    if (!frame || !continuation(s, margin, frame)) return;
    ctx->matched++;
  }
}

static Block before_content(
  Input *s,
  Kind kind,
  uint32_t end,
  Position margin,
  Context *ctx
) {
  ctx->next = (Position){0};
  if (!ends_line(s, spaces(s, margin.pos))) {
    enter_items(s, &margin, ctx);
    margin.pos -= end;
    ctx->next = margin;
  }
  return boundary(kind, end);
}

static Block paragraph(
  Input *s,
  uint32_t body,
  uint32_t end,
  bool first,
  Context *ctx,
  Tokens *items,
  Text *text
) {
  Kind next = last_line(s, body, &end, ctx);
  ctx->task = false;
  ctx->continuing = next == TABLE;
  ctx->tableless = false;
  if (next == SETEXT) {
    body = padding(s, body);
    uint32_t limit = trim_whitespace(s, body, end);
    Kind kind = opening(items, SETEXT, body);
    begin_text(text, SETEXT, body, limit);
    return boundary(
      kind,
      lex_heading(s, SETEXT, body, limit, ctx, items, text)
    );
  }
  uint32_t pos = any_whitespace(s, body, end);
  if (pos == end) pos = body;
  else quote_markers(s, items, body, pos, true);
  uint32_t close = first ? task_close(s, pos, end) : 0;
  if (!close)
    return paragraph_text(s, pos, end, next == DISPLAY, ctx, items, text);
  Kind kind = opening(items, TASK, pos);
  begin_text(text, TASK, pos, close);
  emit_task(s, items, pos, close);
  Position content = {.pos = spaces(s, close + 1), .column = 1};
  ctx->task = content.pos < end;
  ctx->continuing |= ctx->task;
  return before_content(s, kind, close + 1, content, ctx);
}

static Block end_leaf(Context *ctx, uint32_t start) {
  ctx->leaf = (Leaf){0};
  return boundary(END, start);
}

static bool blank_line(Input *s, Position p) {
  return line_stop(at(s, spaces(s, p.pos)));
}

static uint32_t html_block_end(
  Input *s,
  unsigned type,
  uint32_t pos,
  uint32_t end,
  const Context *ctx
) {
  for (;;) {
    if (type <= CDATA) {
      for (; pos < end; pos++) {
        if (
          type == 1 ? raw_end(s, pos) : exact(s, pos, html_forms[type].ending)
        )
          return end;
      }
    }
    if (!newline(at(s, end)) || at(s, next_line(s, end)) < 0) return end;
    Line line = line_after(s, end, ctx);
    if (line.lazy || (type > CDATA && blank_line(s, line.body))) return end;
    pos = line.margin.pos;
    end = line_end(s, pos);
  }
}

static bool code_follows(Input *s, uint32_t eol, const Context *ctx) {
  while (newline(at(s, eol))) {
    Line line = line_after(s, eol, ctx);
    if (line.lazy) return false;
    if (!blank_line(s, line.body)) return line.indented;
    eol = spaces(s, line.body.pos);
  }
  return false;
}

static bool ends_leaf(Input *s, Line line, Context *ctx) {
  uint32_t body = line.body.pos, end = line_end(s, body);
  bool empty = ends_line(s, spaces(s, body));
  switch (ctx->leaf.mode) {
    case INDENT:
    case BRIDGED:
      if (empty && ctx->leaf.mode == INDENT && !code_follows(s, end, ctx))
        return true;
      ctx->leaf.mode = empty ? BRIDGED : INDENT;
      return !empty && !line.indented;
    case DATA:
      return empty ||
        line.indented ||
        block_start(s, line, end, false, ctx) != BLANK;
    default:
      return false;
  }
}

static bool leaf_line(Input *s, uint32_t eol, Context *ctx, Line *line) {
  if (ctx->leaf.mode == FINISHED || !read_to(s, next_line(s, eol)))
    return false;
  *line = line_after(s, eol, ctx);
  return !line->lazy && !ends_leaf(s, *line, ctx);
}

static Block continue_leaf(
  Input *s,
  uint32_t start,
  Context *ctx,
  Tokens *items,
  Text *text
) {
  uint32_t eol = padding(s, start);
  if (undecodable(s, eol)) {
    while (!ends_line(s, eol)) eol++;
    return boundary(INVALID, eol);
  }
  ctx->next.pos = eol - start;
  Line line;
  if (!leaf_line(s, eol, ctx, &line)) return end_leaf(ctx, start);
  uint32_t next = next_line(s, eol);
  ctx->next.pos = 0;
  push(items, NEWLINE, eol, next);
  margin_at(s, next, ctx, items);
  uint32_t body = line.body.pos, end = line_end(s, body);
  Position rest = line.body;
  Kind kind = CODE_TEXT;
  switch (ctx->leaf.mode) {
    case ALIGN: {
      uint32_t limit = trim(s, body, end);
      ctx->leaf.mode = DATA;
      begin_text(text, DELIMITERS, body, limit);
      cells(s, body, limit, true, items);
      return boundary(DELIMITERS, end);
    }
    case DATA:
      return row(s, ROW, body, items, text);
    case MATH:
      if (math_fence(s, line, end)) {
        push(items, MATH_CLOSE, body, body + 2);
        end_leaf(ctx, start);
        return boundary(CLOSING, end);
      }
      kind = MATH_TEXT;
      rest = line.margin;
      break;
    case FENCED:
      if (!line.indented && at(s, body) == ctx->leaf.fence_char) {
        uint32_t close = run(s, body);
        if (close - body >= ctx->leaf.fence_length && spaces(s, close) == end) {
          push(items, CODE_FENCE, body, close);
          end_leaf(ctx, start);
          return boundary(CLOSING, end);
        }
      }
      rest = indent(s, line.margin, ctx->leaf.fence_indent);
      break;
    default:
      break;
  }
  if (rest_start(rest) < end) push(items, kind, rest_start(rest), end);
  return boundary(CODE_LINE, end);
}

static Block close_container(Context *ctx, uint32_t start) {
  ctx->first = false;
  if (ctx->levels[ctx->depth - 1] && !ctx->between) {
    ctx->between = true;
    return boundary(CLOSE_ITEM, start);
  }
  Kind kind = ctx->between ? CLOSE_LIST : CLOSE_QUOTE;
  ctx->between = false;
  ctx->ending -= ctx->ending > 0;
  ctx->depth--;
  ctx->matched = ctx->depth;
  return boundary(kind, start);
}

static bool no_room(const Context *ctx, Text *text) {
  const State *state = text ? &text->scanner->state : NULL;
  size_t used = ctx->depth + (state ? state->references : 0);
  if (used + MIN_QUEUE < QUEUE_SIZE) return false;
  if (state) text->crowded |= reducible(state);
  return true;
}

static Block
list_item(Input *s, Line line, Marker m, Context *ctx, Tokens *items) {
  uint32_t body = line.body.pos;
  Kind kind = opening(items, ctx->between ? ITEM : LIST, body);
  if (!ctx->between) ctx->depth++;
  uint32_t width = m.content.column - line.margin.column;
  ctx->levels[ctx->depth - 1] =
    (uint8_t)((m.type << 5) | (width - MIN_ITEM_WIDTH));
  ctx->between = false;
  ctx->first = true;
  ctx->matched = ctx->depth;
  if (m.end > body + 1) push(items, LIST_NUMBER, body, m.end - 1);
  push(items, LIST_MARKER, m.end - 1, m.end);
  return before_content(s, kind, m.end, m.content, ctx);
}

static uint32_t next_in_container(Input *s, uint32_t eol, Context *ctx) {
  uint32_t first = 0, inner = ctx->depth - 1, quotes = inner, kept = 0;
  if (ctx->first) ctx->levels[inner] |= BLANK_START;
  uint8_t frame = ctx->levels[inner];
  bool previous_blank = ctx->first;
  while (quotes && ctx->levels[quotes - 1]) quotes--;
  while (newline(at(s, eol))) {
    uint32_t next = next_line(s, eol);
    if (ctx->continuing || ctx->matched < ctx->depth) return next;
    Position pos = {.pos = next};
    uint32_t level = prefix(s, &pos, ctx, inner);
    if (level < inner) {
      kept = level + 1;
      break;
    }
    if (quotes && !first) first = next;
    if (!frame) return continuation(s, &pos, frame) ? next : 0;
    eol = spaces(s, pos.pos);
    if (ends_line(s, eol)) {
      if (!ctx->between && (frame & BLANK_START) && previous_blank) return 0;
      previous_blank = true;
      continue;
    }
    if (ctx->between) {
      Line line = line_from(s, pos);
      if (
        line.indented ||
        marker(s, line.body).type != frame >> 5 ||
        rule(s, line.body.pos)
      )
        return 0;
    } else if (!continuation(s, &pos, frame)) return 0;
    return first ? first : next;
  }
  if (first && kept < quotes) kept = quotes;
  ctx->ending = (uint16_t)(ctx->depth - kept);
  return 0;
}

static Block footnote(
  Input *s,
  uint32_t pos,
  uint32_t close,
  uint32_t end,
  Context *ctx,
  Tokens *items,
  Text *text
) {
  uint32_t body = padding(s, close + 2);
  table_start(s, body, end, ctx);
  while (newline(at(s, end))) {
    Line line = line_after(s, end, ctx);
    if (line.lazy || blank_line(s, line.body)) break;
    uint32_t p = spaces(s, line.body.pos), last = line_end(s, p);
    bool table = table_start(s, p, last, ctx);
    if (
      !line.indented &&
      (table ||
        at(s, end - 1) != ' ' ||
        at(s, end - 2) != ' ' ||
        block_start(s, line, last, true, ctx) != BLANK)
    )
      break;
    end = last;
  }
  ctx->tableless = false;
  Kind kind = opening(items, FOOTNOTE, pos);
  note_label(s, items, pos, close);
  push(items, COLON, close + 1, close + 2);
  end = paragraph_text(s, body, end, false, ctx, items, text).end;
  return (Block){.kind = kind, .label = pos + 1, .end = end, .footnote = true};
}

static Block paragraph_start(
  Input *s,
  Line line,
  uint32_t end,
  bool first,
  Context *ctx,
  Tokens *items,
  Text *text
) {
  ctx->continuing = false;
  uint32_t pos = spaces(s, line.body.pos);
  if (ctx->task) return paragraph(s, pos, end, false, ctx, items, text);
  if (table_start(s, pos, end, ctx)) {
    ctx->leaf.mode = ALIGN;
    return row(s, opening(items, TABLE, pos), pos, items, text);
  }
  Definition d = line.indented ? (Definition){0} : definition(s, pos, ctx);
  if (!d.finish) return paragraph(s, pos, end, first, ctx, items, text);
  begin_text(text, DEFINITION, pos, d.finish);
  Block b = {.kind = opening(items, DEFINITION, pos), .end = d.finish};
  b.label = pos + 1;
  if (items) {
    uint32_t colon = emit_value(s, items, OPEN_LABEL, pos, d.close);
    emit_definition(s, items, colon, d.finish);
  }
  uint32_t eol = padding(s, d.finish);
  ctx->next.pos = eol - d.finish;
  ctx->tableless = false;
  ParagraphLine next = paragraph_line(s, eol, ctx, false);
  ctx->continuing = next.kind == PARAGRAPH || next.kind == TABLE;
  return b;
}

static bool leaves_room(Input *s, const Tokens *items, Text *text) {
  State *state = &text->scanner->state;
  const Html html = state->html;
  if (!enqueue(s, items, 1, text)) return false;
  state->html = html;
  state->pending = 0;
  text->queued = 0;
  return true;
}

static uint32_t finish_leaf(Input *s, Tokens *items, uint32_t pos, Text *text) {
  for (uint32_t i = text->open.size; i--;) {
    Token leaf = text->open.data[i];
    switch (leaf.kind) {
      case SPAN_OPEN:
        text->closing = leaf.close;
        return pos;
      case HTML_TEXT:
        push(items, HTML_TEXT, pos, leaf.close + 1);
        return leaves_room(s, items, text) ? leaf.close + 1 : NONE;
      case TARGET_OPEN:
        emit_title(s, items, pos, leaf.close);
        push(items, TARGET_CLOSE, leaf.close, leaf.close + 1);
        pos = leaf.close + 1;
        break;
      default:
        if ((size_t)leaf.kind >= COUNT(values) || !values[leaf.kind].leaf)
          return pos;
        if (pos < leaf.close) {
          push(items, values[leaf.kind].leaf, pos, leaf.close);
          if (!leaves_room(s, items, text)) return NONE;
        }
        pos = close_value(s, items, leaf.kind, leaf.close);
        break;
    }
  }
  return pos;
}

static Kind resume(Input *s, const Context *ctx, Tokens *items, Text *text) {
  restore(text);
  s->container = ctx;
  s->starts_line = newline(text->before);
  if (text->kind == HTML || text->kind == FENCE) {
    Kind body = text->kind == HTML ? HTML_TEXT : INFO_STRING_TEXT;
    push(items, body, text->start, text->limit);
    return MORE;
  }
  if (text->kind == DELIMITERS) {
    cells(s, 0, text->limit, true, items);
    return MORE;
  }
  bool leading = text->kind == CONTINUED_QUOTE || text->kind == TASK;
  if (text->kind == CONTINUED_QUOTE) text->kind = PARAGRAPH;
  uint32_t limit = text->limit;
  uint32_t pos = finish_leaf(s, items, leading ? 0 : text->start, text);
  if (pos == NONE) return MORE;
  Kind kind = MORE;
  if (leading) {
    if (text->open.size) push(items, COLON, pos, pos + 1);
    else kind = BLANK;
    if (quote_markers(s, items, pos, text->start, true) < text->start)
      return BLANK;
    push(items, text->kind, text->start, text->start);
    if (text->kind == TASK) {
      emit_task(s, items, text->start, text->limit);
      return BLANK;
    }
    text->before = -1;
    pos = text->start;
  }
  if (text->kind == CELL) lex_cells(s, items, pos, text);
  else if (text->kind == PARAGRAPH) lex_paragraph(s, items, pos, text);
  else if (text->kind != DEFINITION)
    lex_heading(s, text->kind, pos, limit, ctx, items, text);
  else if (at(s, pos) == ':') emit_definition(s, items, pos, limit);
  else emit_title(s, items, pos, limit);
  return kind;
}

static Block heading(
  Input *s,
  uint32_t body,
  uint32_t after,
  uint32_t last,
  const Context *ctx,
  Tokens *items,
  Text *text
) {
  Block b = {.kind = opening(items, ATX, body)};
  push(items, ATX_MARKER, body, after);
  uint32_t close = last;
  while (close > after && at(s, close - 1) == '#') close--;
  if (!horizontal(at(s, close - 1))) close = last;
  uint32_t pos = spaces(s, after), limit = trim(s, pos, close);
  begin_text(text, ATX, pos, limit);
  b.end = lex_heading(s, ATX, pos, limit, ctx, items, text);
  return b;
}

static Block fenced_code(
  Input *s,
  Line line,
  uint32_t after,
  uint32_t last,
  Context *ctx,
  Tokens *items,
  Text *text
) {
  uint32_t body = line.body.pos, info = padding(s, after);
  last = trim_whitespace(s, after, last);
  Kind kind = opening(items, FENCE, body);
  push(items, CODE_FENCE, body, after);
  if (info < last) {
    begin_text(text, FENCE, info, last);
    push(items, INFO_STRING_TEXT, info, last);
  }
  ctx->leaf = (Leaf){
    .mode = FENCED,
    .fence_char = (uint8_t)at(s, body),
    .fence_length = after - body,
    .fence_indent = (uint8_t)(line.body.column - line.margin.column)
  };
  return boundary(kind, last);
}

static uint32_t alert_end(Input *s, Position margin) {
  Position marker = indent(s, margin, 4);
  uint32_t pos = marker.pos;
  if (marker.column - margin.column >= 4 || !literal(s, pos, "[!")) return 0;
  static const char *const names[] =
    {"note]", "tip]", "important]", "warning]", "caution]"};
  for (unsigned i = 0; i < COUNT(names); i++) {
    if (!literal(s, pos + 2, names[i])) continue;
    uint32_t end = pos + 2 + (uint32_t)strlen(names[i]);
    uint32_t eol = spaces(s, end);
    if (!newline(at(s, eol))) return 0;
    Position next = {.pos = next_line(s, eol)};
    return continuation(s, &next, 0) ? end : 0;
  }
  return 0;
}

static Block
open_block(Input *s, Line line, Context *ctx, Tokens *items, Text *text) {
  uint32_t body = line.body.pos;
  bool first = ctx->first;
  ctx->first = false;
  if (ctx->continuing)
    return paragraph_start(s, line, line_end(s, body), first, ctx, items, text);
  if (line.indented) {
    uint32_t end = line_end(s, body);
    Kind kind = opening(items, INDENTED, rest_start(line.margin));
    push(items, CODE_TEXT, rest_start(line.body), end);
    ctx->leaf.mode = INDENT;
    return boundary(kind, end);
  }
  if (at(s, body) == '>') {
    if (no_room(ctx, text)) return boundary(INVALID, line_end(s, body));
    Position margin = after_marker(s, line.body, 1);
    uint32_t end = ctx->depth ? 0 : alert_end(s, margin);
    Kind kind = opening(items, end ? ALERT : QUOTE, body);
    push(items, BLOCK_QUOTE_MARKER, body, body + 1);
    ctx->levels[ctx->depth++] = 0;
    ctx->matched++;
    if (end) {
      uint32_t pos = spaces(s, margin.pos);
      push(items, OPEN_LABEL, pos, pos + 1);
      push(items, BANG, pos + 1, pos + 2);
      push(items, ALERT_TYPE, pos + 2, end - 1);
      push(items, CLOSE_LABEL, end - 1, end);
      return boundary(kind, end);
    }
    return before_content(s, kind, body + 1, margin, ctx);
  }
  bool ruled = rule(s, body);
  Marker m = marker(s, line.body);
  if (!ruled && m.type) {
    if (no_room(ctx, text)) return boundary(INVALID, line_end(s, body));
    return list_item(s, line, m, ctx, items);
  }
  uint32_t end = line_end(s, body), last = trim(s, body, end);
  if (ruled) {
    Kind kind = opening(items, BREAK, body);
    push(items, BREAK_MARKER, body, last);
    return boundary(kind, last);
  }
  uint32_t after = atx(s, body);
  if (after) return heading(s, body, after, last, ctx, items, text);
  after = fence(s, body, end);
  if (after) return fenced_code(s, line, after, last, ctx, items, text);
  if (display_math(s, body, end, ctx, ctx->depth)) {
    Kind kind = opening(items, DISPLAY, body);
    if (last == body + 2) {
      push(items, MATH_OPEN, body, last);
      ctx->leaf.mode = MATH;
    } else push_math(s, items, body, last, 2);
    return boundary(kind, last);
  }
  unsigned html = html_start(s, body, end);
  if (html) {
    uint32_t start = rest_start(line.margin);
    Kind kind = opening(items, HTML, start);
    end = html_block_end(s, html, body, end, ctx);
    begin_text(text, HTML, start, end);
    push(items, HTML_TEXT, start, end);
    ctx->leaf.mode = FINISHED;
    return boundary(kind, end);
  }
  uint32_t close = note_definition(s, body, end);
  if (close) return footnote(s, body, close, end, ctx, items, text);
  return paragraph_start(s, line, end, first, ctx, items, text);
}

static Block
block(Input *s, uint32_t start, Context *ctx, Tokens *items, Text *text) {
  if (ctx->leaf.mode != NORMAL)
    return continue_leaf(s, start, ctx, items, text);
  Position margin = ctx->next;
  margin.pos += start;
  if (ctx->matched) {
    uint32_t eol = spaces(s, margin.pos);
    if (ends_line(s, eol)) {
      uint32_t next = ctx->ending ? 0 : next_in_container(s, eol, ctx);
      if (!next) return close_container(ctx, start);
      ctx->matched = 0;
      return before_content(s, BLANK, next, (Position){.pos = next}, ctx);
    }
  }
  ctx->next = (Position){0};
  ctx->ending = 0;
  enter_items(s, &margin, ctx);
  if (ctx->matched < ctx->depth - ctx->between) {
    if (continuation(s, &margin, ctx->levels[ctx->matched])) {
      ctx->matched++;
      uint32_t after = margin.pos - horizontal(at(s, margin.pos - 1));
      push(items, BLOCK_QUOTE_MARKER, after - 1, after);
      return before_content(s, CONTINUED_QUOTE, after, margin, ctx);
    }
    ctx->matched = ctx->depth;
  }
  Line line = line_from(s, margin);
  if (ctx->between) return list_item(s, line, marker(s, line.body), ctx, items);
  if (!blank_line(s, line.body)) return open_block(s, line, ctx, items, text);
  uint32_t end = spaces(s, line.body.pos);
  if (undecodable(s, end)) {
    while (undecodable(s, end)) end++;
    return boundary(INVALID, end);
  }
  ctx->matched = 0;
  return boundary(BLANK, next_line(s, end));
}

static uint32_t text_end(Input *s, const Text *text) {
  if (text->kind == PARAGRAPH) return text->limit + text->trailing;
  uint32_t end = line_end(s, text->limit);
  return text->kind == SETEXT ? line_end(s, next_line(s, end)) : end;
}

static bool push_label(Labels *labels, Label label) {
  if (labels->size == labels->capacity) {
    Label *next = grow(labels->data, &labels->capacity, sizeof(Label));
    if (!next) return false;
    labels->data = next;
  }
  labels->data[labels->size++] = label;
  return true;
}

static bool holds_labels(Block b, const Context *ctx) {
  return b.kind != CODE_LINE && ctx->leaf.mode != FINISHED;
}

static bool collect_labels(Input *s, Context ctx, Block b, Index *index) {
  read_to(s, NONE);
  for (uint32_t pos = 0;; b = block(s, pos, &ctx, NULL, NULL)) {
    uint32_t end = holds_labels(b, &ctx) ? b.end : 0;
    for (uint32_t i = pos; i < end; i++) {
      uint32_t slots = label_slots(s, i);
      if (!slots) continue;
      Label label = {.start = i + 1, .ordinal = index->slots, .cell = b.cell};
      index->slots += slots;
      label.end = label_end(s, i, b.end, b.cell, NULL);
      if (!label.end) continue;
      Labels *labels = &index->used;
      if (b.label == i + 1) {
        labels = b.footnote ? &index->notes : &index->defined;
        label.definition = pos ? label.ordinal + 2 : 1;
      }
      if (!push_label(labels, label)) return false;
      label.note =
        labels == &index->used && note_end(s, i, b.end, b.cell) == label.end;
      label.ordinal++;
      if (label.note && !push_label(labels, label)) return false;
    }
    pos = b.end;
    if (pos >= s->size) return !s->failed;
  }
}

static int order_labels(Input *s, Label a, Label b) {
  int order = compare_labels(s, a, b);
  if (order) return order;
  return a.ordinal < b.ordinal ? -1 : a.ordinal > b.ordinal;
}

static void sink(Input *s, Label *data, uint32_t i, uint32_t size) {
  Label label = data[i];
  for (uint32_t child; (child = 2 * i + 1) < size; i = child) {
    if (child + 1 < size && order_labels(s, data[child], data[child + 1]) < 0)
      child++;
    if (order_labels(s, label, data[child]) >= 0) break;
    data[i] = data[child];
  }
  data[i] = label;
}

static void sort_labels(Input *s, Label *data, uint32_t size) {
  for (uint32_t i = size / 2; i--;) sink(s, data, i, size);
  while (size > 1) {
    Label last = data[--size];
    data[size] = data[0];
    data[0] = last;
    sink(s, data, 0, size);
  }
}

static uint32_t last_definition(Input *s, const Labels *labels, Label label) {
  uint32_t lo = 0, hi = labels->size, found = 0;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2;
    int order = compare_labels(s, label, labels->data[mid]);
    if (!order) found = labels->data[mid].definition;
    if (order < 0) hi = mid;
    else lo = mid + 1;
  }
  return found;
}

static uint32_t mark(uint8_t *bits, uint32_t n) {
  bits[n / 8] |= (uint8_t)(1u << (n % 8));
  return n + 1;
}

static bool index_labels(Input *s, const Scanner *start, Text *text) {
  Index *index = &text->index;
  Block rest = {0};
  if (start->state.saved) {
    rest = (Block){.end = text_end(s, text), .cell = text->kind == CELL};
    read_to(s, rest.end);
    s->container = NULL;
  }
  if (!collect_labels(s, start->state.context, rest, index)) return false;
  index->matches = ts_calloc(2, index->slots / 8 + 1);
  if (!index->matches) return false;
  if (index->used.size) {
    sort_labels(s, index->defined.data, index->defined.size);
    sort_labels(s, index->notes.data, index->notes.size);
  }
  for (uint32_t i = 0; i < index->used.size; i++) {
    Label *label = &index->used.data[i];
    const Labels *labels = label->note ? &index->notes : &index->defined;
    label->definition = last_definition(s, labels, *label);
    if (!label->definition)
      label->definition = matched(start, start->state.bracket + label->ordinal);
    if (label->definition) mark(index->matches, label->ordinal);
  }
  return !s->failed;
}

// Reindexing cannot recover matches with definitions before the limit.
static size_t keep_matches(
  Scanner *scanner,
  const Index *index,
  uint8_t mode,
  uint32_t limit
) {
  State *state = &scanner->state;
  uint32_t size = index->slots / 8 + 1, last = 0;
  uint8_t *kept = memset(index->matches + size, 0, size);
  for (uint32_t i = 0; i < index->used.size; i++) {
    Label label = index->used.data[i];
    bool later =
      label.ordinal >= limit && (mode == CUT || label.definition >= limit + 2);
    if (label.definition && !later) last = mark(kept, label.ordinal);
  }
  pack_matches(scanner, kept, (last + 7) / 8);
  bool whole = limit >= index->slots;
  state->matches = whole ? WHOLE : mode;
  state->limit = whole ? last : limit;
  state->bracket = 0;
  state->least = false;
  return state->references;
}

static void fit_matches(
  Scanner *scanner,
  const Index *index,
  uint8_t mode,
  uint32_t high,
  size_t room
) {
  uint32_t low = 0;
  for (uint32_t mid = high; mid > low; mid = low + (high - low) / 2) {
    if (keep_matches(scanner, index, mode, mid) > room) high = mid;
    else low = mid;
  }
  keep_matches(scanner, index, mode, low);
}

static void share_matches(Scanner *scanner, const Index *index) {
  size_t rest = QUEUE_SIZE - MIN_QUEUE - scanner->state.context.depth;
  if (rest < 2 * MIN_TABLE) rest = 2 * MIN_TABLE;
  size_t needed = keep_matches(scanner, index, PART, 0);
  bool cut = needed + MIN_TABLE > rest;
  size_t room = cut || 4 * needed < rest ? rest / 2 : rest;
  fit_matches(scanner, index, cut ? CUT : PART, index->slots, room);
}

static void shrink_matches(Scanner *scanner, const Index *index) {
  size_t needed = keep_matches(scanner, index, PART, 0);
  fit_matches(scanner, index, PART, LEAST_LIMIT, needed + MIN_TABLE);
  scanner->state.least = true;
}

static void drop_passed_matches(Scanner *scanner) {
  State *state = &scanner->state;
  if (!state->references || state->matches == PART) return;
  if (state->bracket < state->limit) return;
  memmove(
    scanner->bytes,
    scanner->bytes + state->references,
    state->pending + state->saved
  );
  state->references = 0;
  state->bracket = state->limit = 0;
  state->least = false;
}

static bool emit(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  State *state = &scanner->state;
  uint8_t *bytes = scanner->bytes + state->references;
  unsigned offset = 0;
  uint32_t code = bytes[offset++];
  Kind kind = (Kind)(code / 2);
  uint32_t skip = (code & 1) ? get(bytes, &offset) : 0;
  uint32_t length = get(bytes, &offset), rest = 0;
  if (kind == BLOCK_QUOTE_MARKER || kind == CONTINUED_QUOTE) {
    rest = length - 1;
    if (length % 2) kind = BLOCK_QUOTE_MARKER;
    length = kind == BLOCK_QUOTE_MARKER;
    while (any_space(lexer->lookahead)) lexer->advance(lexer, true);
  }
  if (!valid[kind]) return false;
  for (uint32_t i = 0; i < skip + length; i++) {
    if (ended(lexer)) return false;
    take_scalar(lexer, i < skip);
  }
  lexer->result_symbol = (TSSymbol)kind;
  lexer->mark_end(lexer);
  if (rest) {
    bytes[1] = (uint8_t)rest;
    return true;
  }
  state->pending -= (uint16_t)offset;
  memmove(bytes, bytes + offset, state->pending + state->saved);
  return true;
}

static Block give_up(Input *s, uint32_t end, Text *text) {
  Scanner *scanner = text->scanner;
  if (text->kind != BLANK) {
    end = line_end(s, text_end(s, text));
    scanner->state.html = (Html){0};
  }
  scanner->state.pending = scanner->state.saved = 0;
  put_token(scanner, INVALID, 0, end);
  text->queued = end;
  return boundary(INVALID, end);
}

static bool failed(const Input *s, const Tokens *items, const Text *text) {
  return s->failed || items->failed || text->open.failed;
}

static void skip_margin(TSLexer *lexer, Position *next) {
  if (!next->column) return;
  while (next->pos > (next->remaining > 0) && horizontal(lexer->lookahead)) {
    lexer->advance(lexer, true);
    next->pos--;
  }
}

static Block read_block(Input *s, Tokens *items, Text *text) {
  State *state = &text->scanner->state;
  Context *ctx = &state->context;
  items->size = 0;
  text->reindex = text->crowded = text->exceeded = false;
  text->queued = text->counted = 0;
  text->ordinal = state->bracket;
  Block b = {.kind = MORE};
  if (state->saved) b.kind = resume(s, ctx, items, text);
  else if (s->size || !ended(s->lexer)) b = block(s, 0, ctx, items, text);
  else if (ctx->leaf.mode != NORMAL) b = end_leaf(ctx, 0);
  else b = close_container(ctx, 0);
  if (b.label && state->matches == PART && state->bracket >= state->limit)
    text->reindex = true;
  if (b.kind == END) {
    if (state->html.mode != H_DATA) b.kind = HTML_STOP;
    state->html = (Html){0};
  }
  if (b.kind == INVALID) text->exceeded = true;
  if (!state->saved && !failed(s, items, text)) enqueue(s, items, 1, text);
  return b;
}

static bool scan(
  Input *s,
  const Scanner *start,
  const bool *valid,
  Tokens *items,
  Text *text
) {
  TSLexer *lexer = s->lexer;
  Scanner *scanner = text->scanner;
  State *state = &scanner->state;
  Context *ctx = &state->context;
  text->ctx = ctx;
  if (ended(lexer) && ctx->leaf.mode == NORMAL && !ctx->depth) return false;
  lexer->mark_end(lexer);
  Block b = read_block(s, items, text);
  if (text->reindex || text->crowded) {
    if (!index_labels(s, start, text)) return false;
    if (text->reindex) {
      *scanner = *start;
      share_matches(scanner, &text->index);
      b = read_block(s, items, text);
    }
    if (text->crowded) {
      const Scanner full = *scanner;
      *scanner = *start;
      shrink_matches(scanner, &text->index);
      if (state->references <= full.state.references)
        b = read_block(s, items, text);
      else *scanner = full;
    }
  }
  if (failed(s, items, text)) return false;
  if (b.kind != INVALID && !valid[b.kind]) return false;
  if (b.kind == HTML_STOP) *ctx = start->state.context;
  if (b.kind == BLANK && !items->size) {
    if (s->size > b.end) put_token(scanner, BLANK, 0, b.end);
    else lexer->mark_end(lexer);
  }
  if (text->exceeded) b = give_up(s, b.end, text);
  bool counts = state->matches == PART && state->references;
  uint32_t end = holds_labels(b, ctx) ? text->queued : 0;
  for (
    uint32_t i = 0; i < end && (counts || state->bracket < state->limit); i++
  )
    state->bracket += label_slots(s, i);
  drop_passed_matches(scanner);
  lexer->result_symbol = (TSSymbol)b.kind;
  return !failed(s, items, text);
}

static bool leaf_ended(const bool *valid) {
  return valid[END] &&
    !valid[INVALID] &&
    (valid[TEXT] || valid[CELL] || valid[CODE_TEXT] || valid[MATH_TEXT]);
}

void *tree_sitter_markdown_external_scanner_create(void) {
  return ts_calloc(1, sizeof(Scanner));
}

void tree_sitter_markdown_external_scanner_destroy(void *payload) {
  ts_free(payload);
}

unsigned
tree_sitter_markdown_external_scanner_serialize(void *payload, char *buffer) {
  if (!payload) return 0;
  const Scanner *scanner = payload;
  const State *state = &scanner->state;
  unsigned header = HEADER_SIZE + state->context.depth;
  unsigned tokens = state->references + state->pending + state->saved;
  memcpy(buffer, state, header);
  memcpy(buffer + header, scanner->bytes, tokens);
  return header + tokens;
}

void tree_sitter_markdown_external_scanner_deserialize(
  void *payload,
  const char *buffer,
  unsigned length
) {
  if (!payload) return;
  Scanner *scanner = payload;
  if (length < HEADER_SIZE || length > TREE_SITTER_SERIALIZATION_BUFFER_SIZE) {
    scanner->state = (State){0};
    return;
  }
  memcpy(&scanner->state, buffer, HEADER_SIZE);
  uint32_t depth = scanner->state.context.depth;
  if (
    depth +
        scanner->state.references +
        scanner->state.pending +
        scanner->state.saved !=
      length - HEADER_SIZE ||
    depth > QUEUE_SIZE - MIN_QUEUE ||
    scanner->state.html.mode > H_BRACKET
  ) {
    scanner->state = (State){0};
    return;
  }
  memcpy(scanner->state.context.levels, buffer + HEADER_SIZE, depth);
  memcpy(
    scanner->bytes,
    buffer + HEADER_SIZE + depth,
    length - HEADER_SIZE - depth
  );
}

bool tree_sitter_markdown_external_scanner_scan(
  void *payload,
  TSLexer *lexer,
  const bool *valid
) {
  if (!payload) return false;
  Scanner *scanner = payload;
  State *state = &scanner->state;
  if (state->pending) return emit(scanner, lexer, valid);
  if (!state->saved && leaf_ended(valid)) {
    lexer->result_symbol = END;
    return true;
  }
  const Position next = state->context.next;
  if (!state->saved) skip_margin(lexer, &state->context.next);
  const Scanner start = *scanner;
  Input input = {.lexer = lexer};
  Tokens items = {0};
  Text text = {
    .scanner = scanner,
    .saved = start.bytes + start.state.references
  };
  bool ok = scan(&input, &start, valid, &items, &text);
  ts_free(input.data);
  ts_free(items.data);
  ts_free(text.open.data);
  ts_free(text.last_ticks);
  ts_free(text.index.defined.data);
  ts_free(text.index.notes.data);
  ts_free(text.index.used.data);
  ts_free(text.index.matches);
  if (!ok) {
    *scanner = start;
    state->context.next = next;
  }
  return ok;
}

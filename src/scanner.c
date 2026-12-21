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

typedef enum { CONTENT, FIRST, DEFINED } Item;

struct Context {
  uint32_t depth, matched;
  Position next;
  Leaf leaf;
  Item item;
  bool between, continuing, task, tableless;
  uint8_t levels[TREE_SITTER_SERIALIZATION_BUFFER_SIZE];
};

enum { BITS, RUNS, CUT_RUNS };

typedef struct {
  uint8_t mode, quote;
  bool closing, literal;
} Html;

// Keep the serialized header free of padding for bytewise comparison.
typedef struct {
  uint32_t bracket, limit;
  uint16_t references, pending, saved;
  bool indexed;
  uint8_t matches;
  Html html;
  Context context;
} State;

#define HEADER_SIZE offsetof(State, context.levels)
#define QUEUE_SIZE (TREE_SITTER_SERIALIZATION_BUFFER_SIZE - HEADER_SIZE)
#define MAX_PARENTHESES 32
#define MAX_LABEL_LENGTH 999
#define NONE UINT32_MAX
#define MIN_QUEUE 64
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
static bool any_space(int32_t c) {
  return space(c) || c == '\v' || c == '\f';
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

static Position
margin_at(Input *s, uint32_t pos, const Context *ctx, Tokens *items);

static bool unicode_space(int32_t c);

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
    if (s->failed || s->lexer->eof(s->lexer)) return false;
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

static void
emit_parts(Input *s, Tokens *items, Kind kind, uint32_t start, uint32_t end) {
  uint32_t part = start;
  for (uint32_t i = start; i < end; i++) {
    if (i + 1 < end && escape_at(s, i)) {
      if (part < i) push(items, kind, part, i);
      push(items, BACKSLASH_ESCAPE, i, i + 2);
      part = i + 2;
      ++i;
      continue;
    }
    if (at(s, i) != QUOTE_MARKER) continue;
    uint32_t line = i;
    while (line > part && !newline(at(s, line - 1))) line--;
    if (part < line) push(items, kind, part, line);
    push(items, BLOCK_QUOTE_MARKER, i, i + 1);
    part = spaces(s, i + 1);
  }
  if (part < end) push(items, kind, part, end);
}

// Whitespace keeps only its quote markers. Before the content of a paragraph they
// continue its container, which owns them as it owns those before other blocks.
// A scan stops after more markers than the queue takes, so each resumption from
// a cut among them reads a bounded part.
static uint32_t quote_markers(
  Input *s,
  Tokens *items,
  uint32_t pos,
  uint32_t end,
  bool continued
) {
  for (uint32_t count = 0; pos < end && count < QUEUE_SIZE; pos++) {
    if (at(s, pos) != QUOTE_MARKER) continue;
    if (continued) push(items, CONTINUED_QUOTE, pos, pos);
    push(items, BLOCK_QUOTE_MARKER, pos, pos + 1);
    count++;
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

static Position after_marker(Input *s, Position p, uint32_t length) {
  p.pos += length;
  p.column += length;
  return indent(s, p, 1);
}

static void continue_at(Context *ctx, Position p, uint32_t consumed) {
  p.pos -= consumed;
  ctx->next = p;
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
  bool underline, table;
} ParagraphLine;

static ParagraphLine
paragraph_line(Input *s, uint32_t eol, Context *ctx, bool allow_setext);

static uint32_t
continuation_body(Input *s, uint32_t eol, uint32_t end, Context *ctx) {
  if (end < NONE) return whitespace(s, eol, end);
  ParagraphLine line = paragraph_line(s, eol, ctx, true);
  return line.underline ? 0 : line.body;
}

static bool escaped_pipe(Input *s, uint32_t pos) {
  return at(s, pos) == '\\' && at(s, pos + 1) == '|';
}

static uint32_t
label_end(Input *s, uint32_t open, uint32_t end, bool cell, Context *ctx) {
  unsigned length = 0;
  bool nonblank = false;
  for (uint32_t i = open + 1; i < end && length <= MAX_LABEL_LENGTH; i++) {
    int32_t c = at(s, i);
    if (c == ']') return nonblank || i == open + 1 ? i : 0;
    if (c == '[' || c < 0) break;
    if (newline(c)) {
      length += next_line(s, i) - i;
      uint32_t next = continuation_body(s, i, end, ctx);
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

static uint32_t note_end(Input *s, uint32_t pos, uint32_t end) {
  if (at(s, pos) != '[' || pos + 1 >= end || at(s, pos + 1) != '^') return 0;
  for (uint32_t i = pos + 2; i < end && i - pos <= MAX_LABEL_LENGTH + 1; i++) {
    int32_t c = at(s, i);
    if (c == ']') return i > pos + 2 ? i : 0;
    if (unicode_space(c) || c == '\v' || c == '[' || c == '\\') break;
  }
  return 0;
}

static uint32_t note_definition(Input *s, uint32_t pos, uint32_t end) {
  uint32_t close = note_end(s, pos, end);
  if (!close || at(s, close + 1) != ':') return 0;
  return padding(s, close + 2) < end ? close : 0;
}

static void note_label(Tokens *items, uint32_t start, uint32_t close) {
  push(items, NOTE_OPEN, start, start + 1);
  push(items, CARET, start + 1, start + 2);
  push(items, FOOTNOTE_LABEL, start + 2, close);
  push(items, CLOSE_LABEL, close, close + 1);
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
title_end(Input *s, uint32_t start, uint32_t end, Context *ctx) {
  int32_t open = at(s, start);
  if (!one_of(open, "\"'(")) return 0;
  int32_t close = open == '(' ? ')' : open;
  for (uint32_t i = start + 1; i < end; i++) {
    int32_t c = at(s, i);
    if (c == close) return i + 1;
    if (escape_at(s, i)) i++;
    else if (newline(c)) {
      if (!continuation_body(s, i, end, ctx)) break;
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

static uint32_t definition_continuation(Input *s, uint32_t eol, Context *ctx) {
  uint32_t body = continuation_body(s, eol, NONE, ctx);
  return body ? padding(s, body) : 0;
}

static uint32_t definition_end(Input *s, uint32_t pos, Context *ctx) {
  uint32_t begin = padding(s, pos);
  if (newline(at(s, begin))) begin = definition_continuation(s, begin, ctx);
  uint32_t finish = begin ? destination_end(s, begin, NONE) : 0;
  if (!finish || finish == begin) return 0;
  uint32_t title = padding(s, finish), eol = title;
  if (line_stop(at(s, eol))) title = definition_continuation(s, eol, ctx);
  else if (title == finish) return 0;
  uint32_t stop = title ? title_end(s, title, NONE, ctx) : 0;
  if (stop && line_stop(at(s, padding(s, stop)))) return stop;
  return line_stop(at(s, eol)) ? finish : 0;
}

static uint32_t
close_leaf(Input *s, Tokens *items, Kind open, uint32_t pos, uint32_t close) {
  Kind leaf = LINK_TITLE, closer = open;
  if (open == OPEN_LABEL) {
    leaf = LINK_LABEL;
    closer = CLOSE_LABEL;
  } else if (open == LT) {
    leaf = DESTINATION_TEXT;
    closer = GT;
  } else if (open == TITLE_OPEN) closer = TITLE_CLOSE;
  emit_parts(s, items, leaf, pos, close);
  push(items, closer, close, close + 1);
  return close + 1;
}

static uint32_t
emit_leaf(Input *s, Tokens *items, Kind open, uint32_t pos, uint32_t close) {
  push_open(items, open, pos, pos + 1, close);
  return close_leaf(s, items, open, pos + 1, close);
}

static void emit_title(Input *s, Tokens *items, uint32_t pos, uint32_t stop) {
  uint32_t title = any_whitespace(s, pos, stop);
  quote_markers(s, items, pos, title, false);
  int32_t c = at(s, title);
  Kind open = c == '"' ? DOUBLE_QUOTE : c == '\'' ? SINGLE_QUOTE : TITLE_OPEN;
  uint32_t end = title_end(s, title, stop, NULL);
  if (!end) return;
  emit_leaf(s, items, open, title, end - 1);
  quote_markers(s, items, end, stop, false);
}

static void emit_target(Input *s, Tokens *items, uint32_t pos, uint32_t stop) {
  uint32_t begin = any_whitespace(s, pos, stop);
  uint32_t end = destination_end(s, begin, stop);
  if (!end) return;
  quote_markers(s, items, pos, begin, false);
  if (at(s, begin) == '<') emit_leaf(s, items, LT, begin, end - 1);
  else if (begin < end) {
    uint32_t first = items->size;
    emit_parts(s, items, DESTINATION_TEXT, begin, end);
    // A queue cut after the first part resumes the rest of the destination.
    if (first < items->size) items->data[first].close = end;
  }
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
  uint32_t close = at(s, pos) == '[' ? label_end(s, pos, NONE, false, ctx) : 0;
  if (!close || close == pos + 1 || at(s, close + 1) != ':')
    return (Definition){0};
  return (Definition){close, definition_end(s, close + 2, ctx)};
}

typedef struct {
  uint32_t start, end, ordinal;
  bool cell;
} Label;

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

// One byte holds the kind and whether a skip follows.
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

static void pack_matches(Scanner *scanner, const uint8_t *bits, uint32_t size) {
  State *state = &scanner->state;
  state->matches = RUNS;
  for (uint32_t i = 0; i < size && state->matches == RUNS;) {
    uint32_t start = i++;
    uint16_t packed = state->pending;
    while (i < size && bits[i] == bits[start]) i++;
    put(scanner, i - start);
    put_byte(scanner, bits[start]);
    if (unused(scanner) < MIN_QUEUE) {
      state->matches = CUT_RUNS;
      state->limit = 8 * start;
      state->pending = packed;
    } else if (state->pending >= size) {
      memcpy(scanner->bytes, bits, size);
      state->matches = BITS;
      state->pending = (uint16_t)size;
    }
  }
  state->references = state->pending;
  state->pending = 0;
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
  // These body modes also identify GFM HTML block types 2 through 5.
  COMMENT = 2,
  INSTRUCTION,
  DECLARATION,
  CDATA,
  // These modes skip layout between markup components outside quotes.
  H_TAG,
  H_EQUALS,
  H_VALUE,
  H_DECLARATION_BODY,
  H_DOCTYPE_NAME,
  H_DOCTYPE_EXTERNAL,
  H_PUBLIC_IDENTIFIER,
  H_SYSTEM_IDENTIFIER,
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
    if (
      any_space(at(s, p)) ||
      at(s, p) == '>' ||
      (!raw && at(s, p) == '/' && at(s, p + 1) == '>')
    )
      return raw ? 1 : 6;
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

static bool
continuation(Input *s, Position *pos, uint8_t frame, Tokens *items) {
  if (frame) {
    unsigned width = frame & 31;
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
    push(items, BLOCK_QUOTE_MARKER, m.pos, m.pos + 1);
    *pos = after_marker(s, m, 1);
  }
  return true;
}

static uint32_t prefix(
  Input *s,
  Position *pos,
  const Context *ctx,
  uint32_t depth,
  Tokens *items
) {
  uint32_t level = 0;
  while (level < depth && continuation(s, pos, ctx->levels[level], items))
    level++;
  return level;
}

static Position
margin_at(Input *s, uint32_t pos, const Context *ctx, Tokens *items) {
  Position margin = {.pos = pos};
  prefix(s, &margin, ctx, ctx->depth, items);
  return margin;
}

typedef struct {
  Position margin, body;
  // How many containers a line from line_after continues.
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
  uint32_t depth = prefix(s, &margin, ctx, ctx->depth, NULL);
  Line line = line_from(s, margin);
  line.depth = depth;
  line.lazy = depth < ctx->depth;
  return line;
}

static bool math_fence(Input *s, Line line, uint32_t end) {
  uint32_t pos = line.body.pos;
  return !line.indented && literal(s, pos, "$$") && spaces(s, pos + 2) == end;
}

// The block opens in the outermost depth containers, where it must also close.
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
    if (prefix(s, &margin, ctx, depth, NULL) < depth) break;
    Line line = line_from(s, margin);
    end = line_end(s, line.body.pos);
    if (math_fence(s, line, end)) return content;
    content |= spaces(s, line.body.pos) < end;
  }
  return false;
}

static bool starts_block(
  Input *s,
  uint32_t body,
  uint32_t end,
  bool in_paragraph,
  const Context *ctx,
  uint32_t depth
) {
  if (
    at(s, body) == '>' ||
    atx(s, body) ||
    fence(s, body, end) ||
    rule(s, body) ||
    note_definition(s, body, end) ||
    display_math(s, body, end, ctx, depth)
  )
    return true;
  Marker m = marker(s, (Position){.pos = body});
  if (m.type && (!in_paragraph || (m.first && spaces(s, m.end) < end)))
    return true;
  unsigned type = html_start(s, body, end);
  return type && (!in_paragraph || type < 7);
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
  if (c < 128) return space(c) || c == '\f';
  return in_ranges(c, space_separator_ranges, COUNT(space_separator_ranges));
}

static bool unicode_punctuation(int32_t c) {
  if (c < 128) return punctuation(c);
  return in_ranges(c, punctuation_ranges, COUNT(punctuation_ranges));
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

typedef struct {
  uint32_t next, top;
  uint32_t bottoms[3][3];
} Pairing;

typedef struct {
  Scanner *scanner;
  const uint8_t *saved;
  Context *ctx;
  bool exceeded;
  uint32_t queued, counted, ordinal;

  Kind kind;
  uint32_t start, limit, trailing;
  int32_t before;
  uint32_t link_close;
  Tokens open;
  uint32_t unclosed[COUNT(html_forms)];
  uint32_t *last_ticks, widest, ticks_from;
  unsigned widths_start, widths_end;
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
  text->link_close = 0;
  text->open.size = 0;
  text->closing = NONE;
  text->pairing = (Pairing){0};
  text->checked_host = 0;
  text->tick_math_from = text->checked_tick_math = 0;
  memset(text->unclosed, 0xff, sizeof(text->unclosed));
  ts_free(text->last_ticks);
  text->last_ticks = NULL;
  text->widths_start = text->widths_end = 0;
}

static bool referenced(Text *text, uint32_t index) {
  const uint8_t *bytes = text->scanner->bytes;
  const State *state = &text->scanner->state;
  if (index >= state->limit) {
    text->exceeded |= state->matches == CUT_RUNS;
    return false;
  }
  uint32_t n = index / 8, bit = 1u << (index % 8);
  if (state->matches == BITS) return bytes[n] & bit;
  for (unsigned offset = 0; offset < state->references; offset++) {
    uint32_t length = get(bytes, &offset);
    if (n < length) return bytes[offset] & bit;
    n -= length;
  }
  return false;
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
  for (uint32_t i = open->size; i-- && open->data[i].close <= pos;)
    if (open->data[i].close == pos) return &open->data[i];
  return NULL;
}

static bool pairs(Token open, Token close) {
  return (!(open.flags & RIGHT) && !(close.flags & LEFT)) ||
    open.count % 3 == 0 ||
    (open.count + close.count) % 3;
}

static Token *join(Token *first, unsigned width, Kind kind) {
  first->kind = kind;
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
  for (; top > bottom; top = data[top - 1].previous) {
    Token opener = data[top - 1];
    if (at(s, opener.start) == at(s, closer.start) && pairs(opener, closer))
      return top;
  }
  return 0;
}

static void
pair_delimiters(Input *s, Tokens *items, Pairing *pairing, const Tokens *open) {
  if (items->failed) return;
  Token *data = items->data;
  for (uint32_t i = pairing->next; i < items->size; i++) {
    Token marks = data[i];
    if (!(marks.flags & (LEFT | RIGHT))) continue;
    int32_t c = at(s, marks.start);
    uint32_t left = i, end = i + marks.count;
    unsigned sign = c == '*' ? 0 : c == '_' ? 1 : 2;
    uint32_t *bottom = &pairing->bottoms[sign][marks.count % 3];
    while ((marks.flags & RIGHT) && left < end) {
      const Token *known = opened(open, data[left].start);
      uint32_t top =
        known ? 0 : matching_opener(s, data, pairing->top, *bottom, marks);
      if (!known && !top) {
        *bottom = i;
        break;
      }
      pairing->top = top;
      Token *opener = known ? NULL : &data[top - 1];
      if (
        known ? known->kind == TEXT : c == '~' && opener->count != marks.count
      ) {
        if (opener) {
          opener->close = marks.start;
          pairing->top = opener->previous;
        }
        break;
      }
      bool wide = known ? known->kind == STRONG_OPEN
                        : opener->rest >= 2 && end - left >= 2;
      unsigned width = c == '~' ? marks.count : wide ? 2 : 1;
      if (opener) {
        Kind kind = c == '~' ? STRIKE_OPEN : wide ? STRONG_OPEN : EM_OPEN;
        opener->rest -= width;
        if (!opener->rest) pairing->top = opener->previous;
        join(opener + opener->rest, width, kind)->close = data[left].start;
      }
      Kind kind = c == '~' ? STRIKE_CLOSE : wide ? STRONG_CLOSE : EM_CLOSE;
      join(data + left, width, kind);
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

static bool can_close_ticks(const Text *text, uint32_t open, uint32_t width) {
  if (text->last_ticks)
    return width <= text->widest && text->last_ticks[width] > open;
  if (!text->widths_start) return true;
  for (unsigned i = text->widths_start; i < text->widths_end;)
    if (get(text->saved, &i) == width) return true;
  return false;
}

static uint32_t
closing_ticks(Input *s, uint32_t open, uint32_t pos, Text *text) {
  uint32_t width = pos - open, end = text->limit;
  if (!can_close_ticks(text, open, width)) return NONE;

  uint32_t widest = 0;
  for (uint32_t i = next_ticks(s, pos, end); i < end;) {
    uint32_t after = run(s, i), length = after - i;
    if (length == width) return i;
    if (length > widest) widest = length;
    i = next_ticks(s, after, end);
  }
  if (widest && !text->last_ticks) {
    text->last_ticks = ts_calloc((size_t)widest + 1, sizeof(uint32_t));
    if (!text->last_ticks) {
      s->failed = true;
      return NONE;
    }
    text->widest = widest;
    text->ticks_from = pos;
    for (uint32_t i = next_ticks(s, pos, end); i < end;) {
      uint32_t after = run(s, i);
      text->last_ticks[after - i] = i;
      i = next_ticks(s, after, end);
    }
  }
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
  if (c < 128) return alnum(c) || c == '_' || c == '-';
  return in_ranges(
    c,
    domain_alphanumeric_ranges,
    COUNT(domain_alphanumeric_ranges)
  );
}

static bool
valid_domain(Input *s, uint32_t start, uint32_t end, uint32_t *checked) {
  uint32_t segment = start, count = 0, last_underscore = 0;
  for (uint32_t i = start; i < end; i++) {
    int32_t c = at(s, i);
    if (c == '_') last_underscore = count + 1;
    if (c == '.') {
      if (segment == i) {
        *checked = i + 1;
        return false;
      }
      segment = i + 1;
      count++;
    }
  }
  *checked = end;
  return segment < end && count && last_underscore < count;
}

static uint32_t
bare_url(Input *s, uint32_t i, uint32_t end, uint32_t *checked) {
  uint32_t domain;
  if (literal(s, i, "https://")) domain = i + 8;
  else if (literal(s, i, "http://")) domain = i + 7;
  else if (at(s, i) == 'w' && run(s, i) == i + 3 && at(s, i + 3) == '.')
    domain = i + 4;
  else return 0;
  if (domain < *checked || domain >= end) return 0;
  uint32_t host = domain;
  while (host < end && (domain_char(at(s, host)) || at(s, host) == '.')) host++;
  uint32_t tail = host;
  while (tail > domain && one_of(at(s, tail - 1), "._")) tail--;
  if (!valid_domain(s, domain, tail, checked)) return 0;

  uint32_t p = host;
  int64_t balance = 0;
  while (p < end && in_url(at(s, p))) {
    balance += (at(s, p) == '(') - (at(s, p) == ')');
    p++;
  }
  while (p > domain) {
    int32_t c = at(s, p - 1);
    if (c == ')' && balance < 0) balance++;
    else if (c == ';') {
      uint32_t q = p - 1;
      while (q > domain && alnum(at(s, q - 1))) q--;
      if (q == domain || q == p - 1 || at(s, q - 1) != '&') break;
      p = q;
    } else if (!one_of(c, "?!.,:*_~")) break;
    p--;
  }
  return host == tail || p == tail ? p : 0;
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
  while (i < end && (alnum(text[i].c) || one_of(text[i].c, ".-_"))) i++;
  while (i > host && text[i - 1].c == '.') i--;
  if (i == host || !alnum(text[i - 1].c)) return 0;
  bool dotted = false;
  for (uint32_t j = host; j < i; j++) {
    if (text[j].c != '.') continue;
    if (j == host || text[j - 1].c == '.') return 0;
    dotted = true;
  }
  if (!dotted) return 0;
  if (xmpp && i < end && text[i].c == '/') {
    i++;
    while (i < end && (alnum(text[i].c) || one_of(text[i].c, "@."))) i++;
  }
  *kind = xmpp || mailto ? BARE_URI : BARE_EMAIL;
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
      t = (Token){.kind = kind, .start = t.start};
      if (i && text[i - 1].end - text[i - 1].start > 1) t.flags |= GLUED;
      i = stop;
    } else i++;
    t.end = text[i - 1].end;
    Token *last = output->size ? &output->data[output->size - 1] : NULL;
    if (last && last->kind == TEXT && t.kind == TEXT && !t.close)
      last->end = t.end;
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

// A [^ opener can match a link definition and, in its second slot, a footnote.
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
  uint32_t close = note_end(s, pos, text->limit);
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
    label = label_end(s, pos, end, text->kind == CELL, text->ctx);
  if (bracket) {
    if (label > pos + 1) {
      if (!referenced(text, ordinal(s, text, pos))) return 0;
    } else {
      uint32_t start = bracket->start + (bracket->kind == IMAGE_OPEN);
      if (
        !referenced(text, bracket->count) ||
        label_end(s, start, end, text->kind == CELL, text->ctx) != i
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
  } else emit_leaf(s, items, OPEN_LABEL, pos, finish - 1);
}

static uint32_t break_line(
  Input *s,
  Tokens *items,
  uint32_t start,
  uint32_t end,
  const Text *text
) {
  bool code = text->closing != NONE, escaped = false;
  uint32_t last = end, next = next_line(s, end);
  while (last > start && at(s, last - 1) == ' ') last--;
  if (end - last < 2) {
    escaped = end > start && at(s, end - 1) == '\\';
    last = end - escaped;
  }
  uint32_t stop = escaped ? last : trim(s, start, last);
  if (start < stop) push(items, TEXT, start, stop);
  Kind kind = last < end ? HARD_LINE_BREAK : SOFT_LINE_BREAK;
  push(items, code ? NEWLINE : kind, last, next);
  return spaces(s, margin_at(s, next, text->ctx, items).pos);
}

static uint32_t finish_leaf(Input *s, Tokens *items, Text *text) {
  uint32_t pos = text->start;
  for (uint32_t i = text->open.size; i--;) {
    Token leaf = text->open.data[i];
    switch (leaf.kind) {
      case SPAN_OPEN:
        text->closing = leaf.close;
        return pos;
      case HTML_TEXT:
        push(items, HTML_TEXT, pos, leaf.close + 1);
        return leaf.close + 1;
      case TARGET_OPEN:
        emit_title(s, items, pos, leaf.close);
        push(items, TARGET_CLOSE, leaf.close, leaf.close + 1);
        pos = leaf.close + 1;
        break;
      case OPEN_LABEL:
      case LT:
      case DOUBLE_QUOTE:
      case SINGLE_QUOTE:
      case TITLE_OPEN:
        pos = close_leaf(s, items, leaf.kind, pos, leaf.close);
        break;
      case DESTINATION_TEXT:
      case BACKSLASH_ESCAPE:
        emit_parts(s, items, DESTINATION_TEXT, pos, leaf.close);
        pos = leaf.close;
        break;
      default:
        return pos;
    }
  }
  return pos;
}

static bool overflows(const Tokens *items) {
  size_t size = 0;
  for (uint32_t i = 0; i < items->size; i++) {
    Kind kind = items->data[i].kind;
    if (kind != BLANK && kind != TEXT)
      size += kind == CHARACTER_REFERENCE ? 6 : 2;
  }
  return size >= QUEUE_SIZE;
}

static uint32_t inline_math_end(Input *s, uint32_t start, Text *text) {
  const uint32_t limit = text->limit;
  bool ticks = at(s, start) == '`';
  uint32_t body = start + ticks;
  if (body >= limit || (!ticks && unicode_space(at(s, body)))) return 0;
  if (ticks && body < text->checked_tick_math) return 0;
  uint32_t i = body;
  for (; i < limit; i++) {
    int32_t c = at(s, i);
    if (line_stop(c)) break;
    if (escape_at(s, i)) {
      i++;
      continue;
    }
    if (ticks) {
      if (c != '`' || i + 1 >= limit || at(s, i + 1) != '$') continue;
      return spaces(s, body) < i ? i + 2 : 0;
    }
    if (c != '$') continue;
    if (
      i == body ||
      unicode_space(at(s, i - 1)) ||
      (i + 1 < limit && (digit(at(s, i + 1)) || at(s, i + 1) == '$'))
    )
      break;
    return i + 1;
  }
  if (ticks) {
    text->tick_math_from = body;
    text->checked_tick_math = i;
  }
  return 0;
}

static void
push_math(Tokens *items, uint32_t start, uint32_t end, uint32_t width) {
  push(items, MATH_OPEN, start, start + width);
  push(items, MATH_TEXT, start + width, end - width);
  push(items, MATH_CLOSE, end - width, end);
}

static Token construct_at(Input *s, uint32_t i, Text *text) {
  const uint32_t limit = text->limit;
  Token t = {.kind = BLANK, .start = i, .end = i + 1};
  if (text->closing != NONE) {
    if (i == text->closing) {
      text->closing = NONE;
      t.kind = SPAN_CLOSE;
      t.end = run(s, i);
    } else {
      t.kind = CODE_TEXT;
      while (t.end < text->closing && !newline(at(s, t.end))) t.end++;
    }
    return t;
  }
  int32_t c = at(s, i);
  switch (c) {
    case '$': {
      t.end = run(s, i);
      if (t.end != i + 1) break;
      uint32_t end = inline_math_end(s, t.end, text);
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
      if (!punctuation(at(s, t.end))) break;
      t.end += 1 + (text->kind == CELL && escaped_pipe(s, t.end));
      t.kind = BACKSLASH_ESCAPE;
      break;
    case '&': {
      uint32_t end = entity_end(s, i);
      if (!end) break;
      t.end = end;
      t.kind = CHARACTER_REFERENCE;
      break;
    }
    case '<': {
      uint32_t end = autolink(s, i, limit, text->kind == CELL, &t.kind);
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

static bool bracket_open(Kind kind) {
  return kind == LINK_OPEN || kind == IMAGE_OPEN;
}

typedef struct {
  Tokens pairs;
  uint32_t next, opener, close, link;
} Brackets;

// Resolve each group before a bare URL can consume its closing bracket.
// Keep nested openers in source order, including those that remain literal.
static void match_brackets(Input *s, Text *text, Tokens *pairs, uint32_t i) {
  ordinal(s, text, i);
  Text probe = *text;
  uint32_t top = 0, last_link = 0;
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
    Token t = construct_at(s, i, &probe);
    i = t.end;
    if (bracket_open(t.kind)) {
      t.previous = top;
      t.count = ordinal(s, &probe, t.start);
      copy(pairs, t);
      if (pairs->failed) break;
      top = pairs->size;
    } else if (t.kind == SPAN_OPEN) i = run(s, t.close);
    else if (t.kind == URI || t.kind == EMAIL_ADDRESS) last_link = i;
  } while (top && i < probe.limit && !s->failed);
  if (!text->last_ticks) ts_free(probe.last_ticks);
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
      match_brackets(s, text, &b->pairs, i);
      b->next = 0;
      if (b->pairs.failed || s->failed) return t;
    }
    Token match = b->pairs.data[b->next++];
    if (match.close && match.end <= b->close) {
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
      t.kind = BARE_URI;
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
  uint32_t finish;
  if (b->opener) {
    Pairing inner = {.next = b->opener};
    pair_delimiters(s, items, &inner, &text->open);
    for (uint32_t k = b->opener; k < items->size; k++) items->data[k].flags = 0;
    Token open = items->data[b->opener - 1];
    finish = open.rest;
    b->opener = open.previous;
  } else {
    pair_delimiters(s, items, &text->pairing, &text->open);
    text->pairing.top = 0;
    finish = link_end(s, text, NULL, b->close);
  }
  close_bracket(s, items, b->close, finish);
  b->close =
    b->opener ? items->data[b->opener - 1].close : saved_close(text, finish);
  return finish;
}

static void add(Input *s, Tokens *items, Token t, Brackets *b) {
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
    push_math(items, t.start, t.end, at(s, t.start + 1) == '`' ? 2 : 1);
    return;
  }
  if (t.kind == NOTE_OPEN) {
    note_label(items, t.start, t.end - 1);
    return;
  }
  if (t.kind == URI || t.kind == EMAIL_ADDRESS) {
    push(items, LT, t.start, t.start + 1);
    push(items, t.kind, t.start + 1, t.end - 1);
    push(items, GT, t.end - 1, t.end);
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
  uint32_t goal = QUEUE_SIZE / 2;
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
      pair_delimiters(s, items, &text->pairing, &text->open);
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
      }
      goal += goal / 4;
    }
    referred = 0;
    if (newline(c)) {
      i = start = break_line(s, items, start, i, text);
      continue;
    }
    if (i == brackets.close) {
      if (start < i) push(items, TEXT, start, i);
      i = start = finish_link(s, text, &brackets, items);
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
    add(s, items, t, &brackets);
  }
  if (brackets.pairs.failed) items->failed = true;
  ts_free(brackets.pairs.data);
  if (start < i) push(items, TEXT, start, i);
  pair_delimiters(s, items, &text->pairing, &text->open);
  if (candidates) find_addresses(s, text, items, first);
  return i;
}

static bool
separable(Input *s, const Text *text, Token last, Token next, bool line) {
  if (text->kind == DELIMITERS) return last.kind == PIPE;
  if (line) return next.kind != BLOCK_QUOTE_MARKER;
  if (
    (text->kind == PARAGRAPH || text->kind == TASK) &&
    last.kind == BLOCK_QUOTE_MARKER &&
    (last.start < text->start || last.start >= text->limit)
  )
    return at(s, padding(s, last.end)) != QUOTE_MARKER;
  if (next.flags & GLUED) return false;
  int32_t c = at(s, next.start);
  if (one_of(c, "*_~") && at(s, last.end - 1) == c) return false;
  switch (last.kind) {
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
    case GT:
    case LINK_TITLE:
    case TARGET_CLOSE:
    case BARE_URI:
    case BARE_EMAIL:
      return true;
    case DESTINATION_TEXT:
      return next.kind != GT;
    case CLOSE_LABEL:
      return next.kind != COLON;
    case LINK_CLOSE:
      return next.kind != TARGET_OPEN && next.kind != OPEN_LABEL;
    default:
      return false;
  }
}

static void put_open(Scanner *scanner, Token token, uint32_t cut) {
  if (token.close < cut) return;
  put(scanner, token.kind);
  put(scanner, token.close - cut);
}

static bool save(
  Input *s,
  const Tokens *items,
  uint32_t used,
  uint32_t cut,
  uint32_t start,
  const Text *text
) {
  Scanner *scanner = text->scanner;
  uint32_t unclosed = 0;
  for (unsigned i = COMMENT; i <= CDATA; i++)
    if (text->unclosed[i] < cut) unclosed |= 1u << i;
  // Keep the start of the paragraph or checkbox across cuts in its quote markers.
  bool leading = text->kind == PARAGRAPH && cut <= text->start;
  put(scanner, leading ? CONTINUED_QUOTE : text->kind);
  put(scanner, (uint32_t)(preceding(s, text, cut) + 1));
  uint32_t limit = cut > text->limit ? cut : text->limit;
  if (leading || text->kind == TASK) start = text->start;
  put(scanner, (start < limit ? start : limit) - cut);
  put(scanner, limit - cut);
  if (text->kind == PARAGRAPH)
    put(scanner, text->limit + text->trailing - limit);
  put(scanner, unclosed);
  bool checked = text->tick_math_from <= cut && text->checked_tick_math > cut;
  put(scanner, checked ? text->checked_tick_math - cut : 0);
  for (uint32_t i = 0; i < text->open.size; i++)
    put_open(scanner, text->open.data[i], cut);
  for (uint32_t i = 0; i < used; i++) put_open(scanner, items->data[i], cut);
  return unused(scanner);
}

// Only a complete list of possible widths can rule out a closing run.
static void save_tick_widths(Input *s, Text *text, uint32_t cut) {
  Scanner *scanner = text->scanner;
  uint16_t pending = scanner->state.pending;
  if (text->last_ticks && cut >= text->ticks_from) {
    put_byte(scanner, INVALID);
    uint32_t end = text->limit;
    for (uint32_t i = next_ticks(s, cut, end); i < end && unused(scanner);) {
      // Escapes shorten an opening run, never a closing run inside code.
      uint32_t before = i, after = run(s, i);
      while (before > cut && at(s, before - 1) == '\\') before--;
      uint32_t width = after - i - (i - before) % 2;
      if (text->last_ticks[width] > i) {
        put(scanner, width);
        text->last_ticks[width] = 0;
      }
      i = next_ticks(s, after, end);
    }
    if (!unused(scanner)) scanner->state.pending = pending;
  } else if (text->widths_start) {
    unsigned marker = text->widths_start - 1;
    unsigned size = text->widths_end - marker;
    if (size > unused(scanner)) return;
    memcpy(
      scanner->bytes + scanner->state.references + pending,
      text->saved + marker,
      size
    );
    scanner->state.pending += (uint16_t)size;
  }
}

static void restore(Text *text) {
  Scanner *scanner = text->scanner;
  State *state = &scanner->state;
  const uint8_t *bytes = text->saved;
  unsigned offset = 0;
  Kind kind = (Kind)get(bytes, &offset);
  int32_t before = (int32_t)get(bytes, &offset) - 1;
  uint32_t start = get(bytes, &offset);
  begin_text(text, kind, start, get(bytes, &offset));
  if (kind == PARAGRAPH || kind == CONTINUED_QUOTE)
    text->trailing = get(bytes, &offset);
  text->before = before;
  uint32_t unclosed = get(bytes, &offset);
  for (unsigned i = COMMENT; i <= CDATA; i++)
    if (unclosed & (1u << i)) text->unclosed[i] = 0;
  text->checked_tick_math = get(bytes, &offset);
  while (offset < state->saved) {
    Kind construct = (Kind)get(bytes, &offset);
    // INVALID separates open constructs from the optional list of widths.
    if (construct == INVALID) {
      text->widths_start = offset;
      text->widths_end = state->saved;
      break;
    }
    uint32_t close = get(bytes, &offset);
    if (construct == LINK_OPEN) text->link_close = close;
    push_open(&text->open, construct, 0, 0, close);
  }
  state->saved = 0;
}

// Keep references intact through autolink resolution and across queue cuts.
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
  uint32_t body = margin_at(s, pos, text->ctx, NULL).pos;
  return text->kind == HTML ? body : spaces(s, body);
}

// Decide which construct owns the gap before queuing its line breaks and markers.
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
      (html_name_start(c, true) ||
        (c == '/' && pos + 1 < end && at(s, pos + 1) == '>')));
  return html_token(html, continues ? H_TAG : H_STOP, kind, start, stop);
}

// Split only ranges already classified as HTML by the Markdown scanner.
static Token
html_piece(Input *s, Html *html, uint32_t pos, uint32_t end, const Text *text) {
  if (newline(preceding(s, text, pos))) {
    uint32_t body = html_margin(s, pos, text);
    if (body > pos)
      return html_token(html, html->mode, HTML_GAP_SPACE, pos, body);
  }
  if (
    html->mode >= H_TAG && html->mode <= H_SYSTEM_IDENTIFIER && !html->quote
  ) {
    uint32_t start = pos;
    while (pos < end && any_space(at(s, pos))) pos++;
    if (pos == end)
      return html_token(html, html->mode, HTML_GAP_SPACE, start, end);
    if (at(s, pos) == QUOTE_MARKER)
      return html_token(html, html->mode, BLOCK_QUOTE_MARKER, pos, pos + 1);
  }
  uint32_t i = pos;
  int32_t c = at(s, pos);
  switch (html->mode) {
    case H_DATA:
      if (newline(c))
        return html_token(html, H_DATA, HTML_GAP_SPACE, pos, next_line(s, pos));
      switch (html_opener(s, pos, end, html->literal)) {
        case H_START_TAG:
          return html_token(html, H_NAME, LT, pos, pos + 1);
        case H_END_TAG:
          html->closing = true;
          html->literal = false;
          return html_token(html, H_NAME, LT, pos, pos + 2);
        case COMMENT:
          return html_token(html, COMMENT, COMMENT_OPEN, pos, pos + 4);
        case INSTRUCTION:
          return html_token(
            html,
            pos + 2 == end ? INSTRUCTION : H_TARGET,
            LT,
            pos,
            pos + 2
          );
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
    case H_EQUALS:
    case H_VALUE:
      if (html->mode == H_EQUALS)
        return tag_token(s, html, EQUALS, i, i + 1, end);
      if (html->mode == H_VALUE) {
        if (one_of(c, "\"'")) {
          html->quote = (uint8_t)c;
          return html_token(
            html,
            H_QUOTED,
            c == '"' ? DOUBLE_QUOTE : SINGLE_QUOTE,
            i,
            i + 1
          );
        }
        html->mode = H_BARE;
        break;
      }
      if (c == '>') {
        html->closing = false;
        return html_token(html, H_DATA, GT, i, i + 1);
      }
      if (c == '/') {
        html->literal = false;
        return html_token(html, H_DATA, GT, i, i + 2);
      }
      uint32_t name = html_name(s, i, true);
      return tag_token(s, html, ATTRIBUTE_NAME, i, name, end);
    case H_QUOTED:
      if (c == html->quote) {
        html->quote = 0;
        return tag_token(
          s,
          html,
          c == '"' ? DOUBLE_QUOTE : SINGLE_QUOTE,
          pos,
          pos + 1,
          end
        );
      }
      break;
    case H_BARE:
      break;
    case H_KEYWORD:
      i = declaration_name(s, pos, end);
      if (i - pos == 7 && exact(s, pos, "DOCTYPE"))
        return html_token(html, H_DOCTYPE_NAME, DOCTYPE_KEYWORD, pos, i);
      return html_token(html, H_DECLARATION_BODY, DECLARATION_KEYWORD, pos, i);
    case H_DECLARATION_BODY:
      html->mode = DECLARATION;
      break;
    case H_DOCTYPE_NAME:
      while (i < end && !any_space(at(s, i)) && at(s, i) != '>') i++;
      if (i != pos)
        return html_token(html, H_DOCTYPE_EXTERNAL, DOCTYPE_NAME, pos, i);
      html->mode = DECLARATION;
      break;
    case H_DOCTYPE_EXTERNAL:
      if (end - i >= 6 && literal(s, i, "public"))
        return html_token(html, H_PUBLIC_IDENTIFIER, DOCTYPE_PUBLIC, i, i + 6);
      if (end - i >= 6 && literal(s, i, "system"))
        return html_token(html, H_SYSTEM_IDENTIFIER, DOCTYPE_SYSTEM, i, i + 6);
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
                                                       : H_DECLARATION_BODY;
        html->quote = 0;
      } else html->quote = (uint8_t)c;
      return html_token(
        html,
        html->mode,
        c == '"' ? DOUBLE_QUOTE : SINGLE_QUOTE,
        i,
        i + 1
      );
    case H_CDATA:
      return html_token(html, H_BRACKET, CDATA_KEYWORD, pos, pos + 5);
    case H_BRACKET:
      return html_token(html, CDATA, OPEN_LABEL, pos, pos + 1);
    case H_TARGET:
      while (i < end && !any_space(at(s, i)) && !exact(s, i, "?>")) i++;
      if (i != pos)
        return html_token(html, INSTRUCTION, PROCESSING_TARGET, pos, i);
      html->mode = INSTRUCTION;
      break;
  }
  unsigned form = html->mode >= COMMENT && html->mode <= CDATA ? html->mode : 0;
  Kind kind = html->mode == H_DATA ? HTML_TEXT : ATTRIBUTE_TEXT;
  if (form) kind = html_forms[form].body;
  if (html->mode == H_PUBLIC_IDENTIFIER || html->mode == H_SYSTEM_IDENTIFIER) {
    form = DECLARATION;
    kind = DOCTYPE_IDENTIFIER_TEXT;
  }
  while (i < end) {
    c = at(s, i);
    if (newline(c)) {
      if (html->mode == H_DATA || html->mode == H_BARE) break;
      i = next_line(s, i);
      if (i < end && html_margin(s, i, text) != i) break;
      continue;
    }
    if (html->quote && c == html->quote) break;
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
    if (c == '&' && (html->mode != H_DATA || !html->literal)) {
      uint32_t ref = entity_end(s, i);
      if (ref && ref <= end) {
        if (i != pos) break;
        kind = CHARACTER_REFERENCE;
        i = ref;
        break;
      }
    }
    i++;
  }
  if (html->mode == H_BARE && (i == end || !bare_value(at(s, i))))
    return tag_token(s, html, kind, pos, i, end);
  return html_token(html, html->mode, kind, pos, i);
}

static void
put_html_gap(Input *s, Scanner *scanner, uint32_t pos, uint32_t end) {
  for (uint32_t i = pos; i < end; i++) {
    if (at(s, i) != QUOTE_MARKER) continue;
    put_token(scanner, BLOCK_QUOTE_MARKER, i - pos, 1);
    pos = i + 1;
  }
  if (pos < end) put_token(scanner, HTML_GAP_SPACE, 0, end - pos);
}

// Queue a recognized compound delimiter before choosing a resumption point.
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

// A cut inside markup keeps an opener with the part that names its form, and a
// line prefix with its last marker.
static bool html_separable(Input *s, Html html, Token t, uint32_t end) {
  switch (html.mode) {
    case H_NAME:
    case H_KEYWORD:
    case H_CDATA:
    case H_BRACKET:
    case H_TARGET:
      return false;
    default:
      return t.kind != BLOCK_QUOTE_MARKER ||
        at(s, padding(s, end)) != QUOTE_MARKER;
  }
}

static void enqueue(Input *s, const Tokens *items, Text *text) {
  Scanner *scanner = text->scanner;
  State *state = &scanner->state;
  const uint16_t queued = state->pending;
  const uint32_t origin = text->queued;
  for (unsigned free = 16; free < QUEUE_SIZE; free *= 2) {
    uint32_t pos = origin, cut = origin, start = origin, used = 0, i = 0;
    uint16_t size = state->pending = queued;
    bool fits = true, line = false;
    Html html = state->html, saved_html = html;
    while (i < items->size) {
      Token t = items->data[i++];
      if (t.kind == BLANK) continue;
      while (i < items->size) {
        Token next = items->data[i];
        if (t.kind != TEXT || next.kind != TEXT) break;
        t.end = next.end;
        i++;
      }
      Token whole = t;
      if (t.kind == HTML_TEXT)
        t = html_piece(s, &html, pos > t.start ? pos : t.start, t.end, text);
      if (t.kind == CHARACTER_REFERENCE)
        put_reference(s, scanner, t, t.start - pos);
      else if (t.kind == HTML_GAP_SPACE) put_html_gap(s, scanner, pos, t.end);
      else if ((t.kind == LT || t.kind == GT) && t.end - t.start > 1)
        put_markup(s, scanner, t, t.start - pos);
      else put_token(scanner, t.kind, t.start - pos, t.end - t.start);
      bool inside = t.end < whole.end;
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
      fits = unused(scanner) >= free;
      if (!fits) break;
      pos = t.end;
      line = t.kind == SOFT_LINE_BREAK ||
        t.kind == HARD_LINE_BREAK ||
        (line && t.kind == BLOCK_QUOTE_MARKER);
      uint32_t next = i;
      while (next < items->size && items->data[next].kind == BLANK) next++;
      if (
        inside ? html_separable(s, html, t, pos)
               : next < items->size &&
            separable(s, text, whole, items->data[next], line)
      ) {
        cut = pos;
        start = inside ? pos : items->data[next].start;
        used = i;
        size = state->pending;
        saved_html = html;
      }
      if (inside) i--;
    }
    if (fits) {
      state->html = html;
      text->queued = pos;
      return;
    }
    if (!size) break;
    state->pending = size;
    if (save(s, items, used, cut, start, text)) {
      state->html = saved_html;
      save_tick_widths(s, text, cut);
      state->saved = state->pending - size;
      state->pending = size;
      text->queued = cut;
      return;
    }
  }
  text->exceeded = true;
}

// Queues the tokens so far and tells whether lexing goes on in this scan.
static bool flush(Input *s, Tokens *items, Text *text) {
  enqueue(s, items, text);
  if (text->exceeded || text->scanner->state.saved) return false;
  items->size = 0;
  return true;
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
  else if (delimiter) pos = spaces(s, pos);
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

static void lex_cells(Input *s, Tokens *items, uint32_t pos, Text *text) {
  while (lex_text(s, items, pos, text) == text->limit) {
    uint32_t stop = spaces(s, text->limit);
    if (at(s, stop) != '|') return;
    push(items, END, text->limit, text->limit);
    pos = after_pipe(s, items, stop);
    if (line_stop(at(s, pos))) return;
    push(items, CELL, pos, pos);
    if (!flush(s, items, text)) return;
    begin_cell(s, pos, text);
  }
}

static Block row(Input *s, Kind kind, uint32_t pos, Tokens *items, Text *text) {
  Block b = {.kind = kind, .end = line_end(s, pos), .cell = true};
  if (!items) return b;
  if (at(s, pos) == '|') pos = after_pipe(s, items, pos);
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
    starts_block(s, p, last, true, ctx, line.depth)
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
      return (ParagraphLine){.body = p, .end = end, .underline = true};
    if (starts_block(s, p, end, !line.lazy, ctx, line.depth))
      return (ParagraphLine){0};
  }
  if (table_start(s, p, end, ctx)) return (ParagraphLine){.table = true};
  return (ParagraphLine){.body = p, .end = end};
}

static ParagraphLine
last_line(Input *s, uint32_t body, uint32_t *end, Context *ctx) {
  // A task body already passed the heading check with its full paragraph.
  bool allow_setext = !ctx->task;
  for (;;) {
    if (padding(s, body) == *end) allow_setext = false;
    ParagraphLine line = paragraph_line(s, *end, ctx, allow_setext);
    if (!line.body || line.underline) return line;
    body = line.body;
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
  Context *ctx,
  Tokens *items,
  Text *text
) {
  uint32_t last = trim_whitespace(s, pos, end), limit = last;
  while (limit > pos && at(s, limit - 1) == QUOTE_MARKER)
    limit = trim_whitespace(s, pos, limit - 1);
  // Nonblank lines can form a paragraph with no inline content.
  if (pos == limit) last = trim(s, pos, end);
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
  if (end - pos <= 3 || at(s, pos) != '[') return 0;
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

static Block paragraph(
  Input *s,
  uint32_t body,
  uint32_t end,
  bool first,
  Context *ctx,
  Tokens *items,
  Text *text
) {
  ParagraphLine next = last_line(s, body, &end, ctx);
  ctx->task = false;
  ctx->continuing = next.table;
  ctx->tableless = false;
  if (next.underline) {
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
  if (!close) return paragraph_text(s, pos, end, ctx, items, text);
  Kind kind = opening(items, TASK, pos);
  begin_text(text, TASK, pos, close);
  emit_task(s, items, pos, close);
  uint32_t after = padding(s, close + 1);
  ctx->task = after < end;
  ctx->continuing |= ctx->task;
  ctx->next.pos = after - (close + 1);
  return boundary(kind, close + 1);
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
  bool empty = spaces(s, body) == end && !undecodable(s, end);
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
        starts_block(s, body, end, false, ctx, line.depth) ||
        (at(s, body) == '|' && spaces(s, body + 1) == end);
    default:
      return false;
  }
}

static bool leaf_line(Input *s, uint32_t eol, Context *ctx, Line *line) {
  if (ctx->leaf.mode == FINISHED || !newline(at(s, eol))) return false;
  uint32_t next = next_line(s, eol);
  if (at(s, next) < 0 && !undecodable(s, next)) return false;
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
    while (!line_stop(at(s, eol)) || undecodable(s, eol)) eol++;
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
      body = line.margin.pos;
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
      body = indent(s, line.margin, ctx->leaf.fence_indent).pos;
      break;
    default:
      break;
  }
  if (body < end) push(items, kind, body, end);
  return boundary(CODE_LINE, end);
}

static bool in_item(const Context *ctx) {
  return ctx->depth && ctx->levels[ctx->depth - 1];
}

static Block close_container(Context *ctx, uint32_t start) {
  ctx->item = CONTENT;
  if (in_item(ctx) && !ctx->between) {
    ctx->between = true;
    return boundary(CLOSE_ITEM, start);
  }
  Kind kind = ctx->between ? CLOSE_LIST : CLOSE_QUOTE;
  ctx->between = false;
  ctx->depth--;
  ctx->matched = ctx->depth;
  return boundary(kind, start);
}

static bool no_room(const Context *ctx, const Text *text) {
  size_t used = ctx->depth + (text ? text->scanner->state.references : 0);
  return used + MIN_QUEUE >= QUEUE_SIZE;
}

static Block list_item(Line line, Marker m, Context *ctx, Tokens *items) {
  uint32_t body = line.body.pos;
  Kind kind = opening(items, ctx->between ? ITEM : LIST, body);
  if (!ctx->between) {
    push(items, ITEM, body, body);
    ctx->depth++;
  }
  ctx->levels[ctx->depth - 1] =
    (uint8_t)((m.type << 5) | (m.content.column - line.margin.column));
  ctx->between = false;
  ctx->item = FIRST;
  ctx->matched = ctx->depth;
  if (m.end > body + 1) push(items, LIST_NUMBER, body, m.end - 1);
  push(items, LIST_MARKER, m.end - 1, m.end);
  continue_at(ctx, m.content, m.end);
  return boundary(kind, m.end);
}

static uint32_t next_in_container(Input *s, uint32_t eol, const Context *ctx) {
  uint32_t first = 0, inner = ctx->depth - 1;
  uint8_t frame = ctx->levels[inner];
  bool empty = ctx->item == FIRST;
  while (newline(at(s, eol))) {
    uint32_t next = next_line(s, eol);
    if (ctx->continuing || ctx->matched < ctx->depth) return next;
    Position pos = {.pos = next};
    for (uint32_t level = 0; level < inner; level++) {
      if (!continuation(s, &pos, ctx->levels[level], NULL)) return 0;
      if (!ctx->levels[level] && !first) first = next;
    }
    if (!frame) return continuation(s, &pos, frame, NULL) ? next : 0;
    eol = spaces(s, pos.pos);
    if (line_stop(at(s, eol)) && !undecodable(s, eol)) {
      unsigned width = frame & 31;
      if (
        !ctx->between &&
        empty &&
        indent(s, pos, width).column - pos.column < width
      )
        return 0;
      empty |= ctx->item == DEFINED;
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
    } else if (!continuation(s, &pos, frame, NULL)) return 0;
    return first ? first : next;
  }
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
  while (newline(at(s, end))) {
    Line line = line_after(s, end, ctx);
    if (line.lazy || blank_line(s, line.body)) break;
    uint32_t p = line.body.pos, last = line_end(s, p);
    if (
      !line.indented &&
      (at(s, end - 1) != ' ' ||
        at(s, end - 2) != ' ' ||
        starts_block(s, p, last, true, ctx, line.depth))
    )
      break;
    end = last;
  }
  Kind kind = opening(items, FOOTNOTE, pos);
  note_label(items, pos, close);
  push(items, COLON, close + 1, close + 2);
  end = paragraph_text(s, body, end, ctx, items, text).end;
  return (Block){.kind = kind, .label = pos + 1, .end = end, .footnote = true};
}

static Block paragraph_start(
  Input *s,
  uint32_t pos,
  uint32_t end,
  Item previous,
  Context *ctx,
  Tokens *items,
  Text *text
) {
  ctx->continuing = false;
  if (table_start(s, pos, end, ctx)) {
    ctx->leaf.mode = ALIGN;
    return row(s, opening(items, TABLE, pos), pos, items, text);
  }
  Definition d = definition(s, pos, ctx);
  if (!d.finish)
    return paragraph(s, pos, end, previous == FIRST, ctx, items, text);
  begin_text(text, DEFINITION, pos, d.finish);
  Block b = {.kind = opening(items, DEFINITION, pos), .end = d.finish};
  b.label = pos + 1;
  if (items) {
    uint32_t colon = emit_leaf(s, items, OPEN_LABEL, pos, d.close);
    emit_definition(s, items, colon, d.finish);
  }
  if (previous != CONTENT) ctx->item = DEFINED;
  uint32_t eol = padding(s, d.finish);
  ctx->next.pos = eol - d.finish;
  ParagraphLine next = paragraph_line(s, eol, ctx, true);
  ctx->continuing = next.body || next.table;
  ctx->tableless &= ctx->continuing;
  return b;
}

// Gives the kind of the empty token that the scan returns at the cut.
static Kind resume(Input *s, const Context *ctx, Tokens *items, Text *text) {
  restore(text);
  s->container = ctx;
  s->starts_line = newline(text->before);
  if (text->kind == HTML) {
    push(items, HTML_TEXT, text->start, text->limit);
    return MORE;
  }
  if (text->kind == DELIMITERS) {
    cells(s, 0, text->limit, true, items);
    return MORE;
  }
  Kind kind = MORE;
  if (text->kind == CONTINUED_QUOTE || text->kind == TASK) {
    if (text->kind == CONTINUED_QUOTE) text->kind = PARAGRAPH;
    if (quote_markers(s, items, 0, text->start, true) < text->start)
      return BLANK;
    push(items, text->kind, text->start, text->start);
    if (text->kind == TASK) {
      emit_task(s, items, text->start, text->limit);
      return BLANK;
    }
    kind = BLANK;
    text->before = -1;
  }
  uint32_t pos = finish_leaf(s, items, text), limit = text->limit;
  // Drain a previously validated tag before reading beyond its closing delimiter.
  if (
    items->size &&
    items->data[items->size - 1].kind == HTML_TEXT &&
    !flush(s, items, text)
  )
    return kind;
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
  Tokens *items
) {
  uint32_t body = line.body.pos, info = padding(s, after);
  last = trim_whitespace(s, after, last);
  Kind kind = opening(items, FENCE, body);
  push(items, CODE_FENCE, body, after);
  if (info < last) push(items, INFO_STRING, info, last);
  ctx->leaf = (Leaf){
    .mode = FENCED,
    .fence_char = (uint8_t)at(s, body),
    .fence_length = after - body,
    .fence_indent =
      (uint8_t)(body - line.margin.pos + (line.margin.remaining > 0))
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
    return continuation(s, &next, 0, NULL) ? end : 0;
  }
  return 0;
}

static Block
open_block(Input *s, Line line, Context *ctx, Tokens *items, Text *text) {
  uint32_t body = line.body.pos;
  Item previous = ctx->item;
  ctx->item = CONTENT;
  if (ctx->continuing) {
    body = spaces(s, body);
    uint32_t end = line_end(s, body);
    if (ctx->task) return paragraph(s, body, end, false, ctx, items, text);
    return paragraph_start(s, body, end, previous, ctx, items, text);
  }
  if (line.indented) {
    uint32_t end = line_end(s, body);
    uint32_t start = line.margin.pos - (line.margin.remaining > 0);
    Kind kind = opening(items, INDENTED, start);
    push(items, CODE_TEXT, body, end);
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
    continue_at(ctx, margin, body + 1);
    return boundary(kind, body + 1);
  }
  bool ruled = rule(s, body);
  Marker m = marker(s, line.body);
  if (!ruled && m.type) {
    if (no_room(ctx, text)) return boundary(INVALID, line_end(s, body));
    return list_item(line, m, ctx, items);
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
  if (after) return fenced_code(s, line, after, last, ctx, items);
  if (display_math(s, body, end, ctx, ctx->depth)) {
    Kind kind = opening(items, DISPLAY, body);
    if (last == body + 2) {
      push(items, MATH_OPEN, body, last);
      ctx->leaf.mode = MATH;
    } else push_math(items, body, last, 2);
    return boundary(kind, last);
  }
  unsigned html = html_start(s, body, end);
  if (html) {
    Kind kind = opening(items, HTML, line.margin.pos);
    end = html_block_end(s, html, body, end, ctx);
    begin_text(text, HTML, line.margin.pos, end);
    push(items, HTML_TEXT, line.margin.pos, end);
    ctx->leaf.mode = FINISHED;
    return boundary(kind, end);
  }
  uint32_t close = note_definition(s, body, end);
  if (close) return footnote(s, body, close, end, ctx, items, text);
  return paragraph_start(s, body, end, previous, ctx, items, text);
}

static Block
block(Input *s, uint32_t start, Context *ctx, Tokens *items, Text *text) {
  if (ctx->leaf.mode != NORMAL)
    return continue_leaf(s, start, ctx, items, text);
  Position margin = ctx->next;
  margin.pos += start;
  if (ctx->matched) {
    uint32_t eol = spaces(s, margin.pos);
    if (line_stop(at(s, eol)) && !undecodable(s, eol)) {
      uint32_t next = next_in_container(s, eol, ctx);
      if (!next) return close_container(ctx, start);
      ctx->next = (Position){0};
      ctx->matched = 0;
      return boundary(BLANK, next);
    }
  }
  ctx->next = (Position){0};
  while (ctx->matched < ctx->depth - ctx->between) {
    uint8_t frame = ctx->levels[ctx->matched];
    if (!continuation(s, &margin, frame, items)) {
      ctx->matched = ctx->depth;
      break;
    }
    ctx->matched++;
    if (!frame) {
      uint32_t after = margin.pos - horizontal(at(s, margin.pos - 1));
      continue_at(ctx, margin, after);
      return boundary(CONTINUED_QUOTE, after);
    }
  }
  Line line = line_from(s, margin);
  if (ctx->between) return list_item(line, marker(s, line.body), ctx, items);
  if (!blank_line(s, line.body)) return open_block(s, line, ctx, items, text);
  uint32_t end = spaces(s, line.body.pos);
  if (undecodable(s, end)) {
    while (undecodable(s, end)) end++;
    return boundary(INVALID, end);
  }
  ctx->matched = 0;
  return boundary(BLANK, next_line(s, end));
}

typedef struct {
  Label *data;
  uint32_t size, capacity;
} Labels;

typedef struct {
  Labels defined, notes, used;
  uint32_t slots;
} Index;

static bool collect_labels(Input *s, Context ctx, Index *index) {
  for (uint32_t pos = 0; at(s, pos) >= 0 || undecodable(s, pos);) {
    Block b = block(s, pos, &ctx, NULL, NULL);
    for (uint32_t i = pos; i < b.end; i++) {
      if (at(s, i) != '[') continue;
      uint32_t number = index->slots;
      index->slots += label_slots(s, i);
      uint32_t close = label_end(s, i, b.end, b.cell, &ctx);
      if (!close) continue;
      Labels *labels = &index->used;
      if (b.label == i + 1)
        labels = b.footnote ? &index->notes : &index->defined;
      if (labels->size == labels->capacity) {
        Label *next = grow(labels->data, &labels->capacity, sizeof(Label));
        if (!next) return false;
        labels->data = next;
      }
      labels->data[labels->size++] = (Label){i + 1, close, number, b.cell};
    }
    pos = b.end;
  }
  return !s->failed;
}

static void sink(Input *s, Label *data, uint32_t i, uint32_t size) {
  Label label = data[i];
  for (uint32_t child; (child = 2 * i + 1) < size; i = child) {
    if (child + 1 < size && compare_labels(s, data[child], data[child + 1]) < 0)
      child++;
    if (compare_labels(s, label, data[child]) >= 0) break;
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

static bool defined(Input *s, const Labels *labels, Label label) {
  uint32_t lo = 0, hi = labels->size;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2;
    int order = compare_labels(s, label, labels->data[mid]);
    if (!order) return true;
    if (order < 0) hi = mid;
    else lo = mid + 1;
  }
  return false;
}

static uint32_t mark(uint8_t *bits, uint32_t n) {
  bits[n / 8] |= (uint8_t)(1u << (n % 8));
  return n + 1;
}

static uint32_t match_labels(Input *s, const Index *index, uint8_t *bits) {
  uint32_t limit = 0;
  sort_labels(s, index->defined.data, index->defined.size);
  sort_labels(s, index->notes.data, index->notes.size);
  for (uint32_t i = 0; i < index->used.size; i++) {
    Label label = index->used.data[i];
    if (defined(s, &index->defined, label)) limit = mark(bits, label.ordinal);
    if (
      index->notes.size &&
      note_end(s, label.start - 1, label.end + 1) == label.end &&
      defined(s, &index->notes, label)
    )
      limit = mark(bits, label.ordinal + 1);
  }
  return limit;
}

static bool index_labels(Scanner *scanner, Input *s) {
  State *state = &scanner->state;
  Index index = {0};
  uint8_t *bits = NULL;
  bool ok = collect_labels(s, state->context, &index);
  if (ok && index.used.size) {
    bits = ts_calloc((index.slots - 1) / 8 + 1, 1);
    ok = bits;
    if (ok) state->limit = match_labels(s, &index, bits);
    if (state->limit) pack_matches(scanner, bits, (state->limit + 7) / 8);
  }
  state->indexed = true;
  ts_free(bits);
  ts_free(index.defined.data);
  ts_free(index.notes.data);
  ts_free(index.used.data);
  return ok && !s->failed;
}

static bool emit(Scanner *scanner, TSLexer *lexer, const bool *valid) {
  State *state = &scanner->state;
  uint8_t *bytes = scanner->bytes + state->references;
  unsigned offset = 0;
  uint32_t code = bytes[offset++];
  if (!valid[code / 2]) return false;
  uint32_t skip = (code & 1) ? get(bytes, &offset) : 0;
  uint32_t length = get(bytes, &offset);
  for (uint32_t i = 0; i < skip + length; i++) {
    if (lexer->eof(lexer)) return false;
    take_scalar(lexer, i < skip);
  }
  lexer->result_symbol = (TSSymbol)(code / 2);
  lexer->mark_end(lexer);
  state->pending -= (uint16_t)offset;
  memmove(bytes, bytes + offset, state->pending + state->saved);
  return true;
}

static bool end_text(TSLexer *lexer) {
  lexer->mark_end(lexer);
  lexer->result_symbol = END;
  return true;
}

static bool has_bracket(Input *s, uint32_t end) {
  for (uint32_t i = 0; i < end; i++)
    if (at(s, i) == '[') return true;
  return false;
}

static Block give_up(Input *s, uint32_t end, Text *text) {
  Scanner *scanner = text->scanner;
  if (text->kind != BLANK) end = line_end(s, text->limit);
  if (text->kind == SETEXT) end = line_end(s, next_line(s, end));
  scanner->state.pending = scanner->state.saved = 0;
  scanner->state.html = (Html){0};
  put_token(scanner, INVALID, 0, end);
  text->queued = end;
  return boundary(INVALID, end);
}

static bool scan(Input *s, const bool *valid, Tokens *items, Text *text) {
  TSLexer *lexer = s->lexer;
  Scanner *scanner = text->scanner;
  State *state = &scanner->state;
  Context ctx = state->context;
  const Html html = state->html;
  text->ctx = &ctx;
  // Preserve state across CLOSE_ITEM so the next item can be reused.
  if (valid[CLOSE_LIST] && !valid[CLOSE_ITEM] && in_item(&ctx))
    ctx.between = true;
  lexer->mark_end(lexer);
  text->ordinal = state->bracket;
  Block b = {.kind = MORE};
  if (state->saved) b.kind = resume(s, &ctx, items, text);
  else if (!lexer->eof(lexer)) b = block(s, 0, &ctx, items, text);
  else if (ctx.leaf.mode != NORMAL) b = end_leaf(&ctx, 0);
  else if (ctx.depth) b = close_container(&ctx, 0);
  else return false;
  if (b.kind == END) {
    bool unfinished = state->html.mode != H_DATA;
    state->html = (Html){0};
    if (unfinished) {
      lexer->result_symbol = HTML_STOP;
      return !s->failed && valid[HTML_STOP];
    }
  }
  if (b.kind != INVALID && !valid[b.kind]) return false;
  if (b.kind == BLANK && !items->size) {
    if (s->size > b.end) {
      put_token(scanner, BLANK, 0, b.end);
    } else lexer->mark_end(lexer);
  }
  if (
    !state->indexed &&
    text->kind != BLANK &&
    text->kind != TASK &&
    text->kind != HTML &&
    has_bracket(s, b.end)
  ) {
    state->pending = state->saved = 0;
    state->html = html;
    if (!index_labels(scanner, s)) return false;
    ctx = state->context;
    items->size = 0;
    text->exceeded = false;
    text->queued = text->counted = 0;
    text->ordinal = state->bracket;
    b = block(s, 0, &ctx, items, text);
  }
  if (b.kind != CLOSE_ITEM || valid[INVALID]) state->context = ctx;
  if (b.kind == INVALID) text->exceeded = true;
  if (!state->saved) enqueue(s, items, text);
  if (s->failed || items->failed || text->open.failed) return false;
  if (text->exceeded) b = give_up(s, b.end, text);
  for (uint32_t i = 0; i < text->queued && state->bracket < state->limit; i++)
    state->bracket += label_slots(s, i);
  lexer->result_symbol = (TSSymbol)b.kind;
  return true;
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
    depth > QUEUE_SIZE ||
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
  if (scanner->state.pending) return emit(scanner, lexer, valid);
  if (valid[TEXT] && valid[END] && !valid[INVALID] && !scanner->state.saved)
    return end_text(lexer);
  Scanner next = *scanner;
  Input input = {.lexer = lexer};
  Tokens items = {0};
  Text text = {
    .scanner = &next,
    .saved = scanner->bytes + scanner->state.references
  };
  bool ok = scan(&input, valid, &items, &text);
  ts_free(input.data);
  ts_free(items.data);
  ts_free(text.open.data);
  ts_free(text.last_ticks);
  if (ok) *scanner = next;
  return ok;
}

// Obsidian-style wikilinks: `[[target]]`, `[[target#subpath|alias]]` and
// embeds `![[target]]`.
//
// The content between the brackets is taken literally, without emphasis,
// escapes or other inline syntax - except that `\|` separates the alias too,
// as in tables a plain `|` would end the cell. A link doesn't span lines,
// and a `[[` before the closing `]]` starts a new link instead.
//
// Each part (target, subpath, alias) keeps its text and its exact source
// columns, so tools can edit e.g. just the target of a link.

#include <string.h>

#include "wikilink.h"
#include <houdini.h>
#include <parser.h>
#include <render.h>

cmark_node_type CMARK_NODE_WIKILINK;

typedef struct {
  char *text;            // NULL if the link has no such part
  int start_column;      // 1-based source column, in bytes
  int end_column;        // exclusive
} wikilink_part;

typedef struct {
  bool is_embed;
  wikilink_part parts[3];  // indexed by cmark_gfm_wikilink_part
} wikilink_data;

static bool is_space(unsigned char c) { return c == ' ' || c == '\t'; }

// Takes the trimmed part `start..<end` of the inline parser's input.
static void set_part(cmark_mem *mem, cmark_inline_parser *inline_parser,
                     wikilink_part *part, int start, int end) {
  cmark_chunk *chunk = cmark_inline_parser_get_chunk(inline_parser);
  while (start < end && is_space(chunk->data[start]))
    start++;
  while (end > start && is_space(chunk->data[end - 1]))
    end--;

  part->text = (char *)mem->calloc(1, end - start + 1);
  memcpy(part->text, chunk->data + start, end - start);

  // Columns through the inline parser: they account for indentation and for
  // bytes removed before inline parsing (escaped pipes in table cells).
  int offset = cmark_inline_parser_get_offset(inline_parser);
  cmark_inline_parser_set_offset(inline_parser, start);
  part->start_column = cmark_inline_parser_get_column(inline_parser);
  part->end_column = part->start_column;
  if (end > start) {
    // After the last byte, not after a removed one that follows it.
    cmark_inline_parser_set_offset(inline_parser, end - 1);
    part->end_column = cmark_inline_parser_get_column(inline_parser) + 1;
  }
  cmark_inline_parser_set_offset(inline_parser, offset);
}

static cmark_node *match(cmark_syntax_extension *self, cmark_parser *parser,
                         cmark_node *parent, unsigned char character,
                         cmark_inline_parser *inline_parser) {
  if (character != '[' && character != '!')
    return NULL;

  cmark_chunk *chunk = cmark_inline_parser_get_chunk(inline_parser);
  const unsigned char *data = chunk->data;
  int len = chunk->len;
  int start = cmark_inline_parser_get_offset(inline_parser);
  bool is_embed = character == '!';
  int open = is_embed ? start + 1 : start;
  if (open + 1 >= len || data[open] != '[' || data[open + 1] != '[')
    return NULL;

  int inner_start = open + 2;
  int closing = -1;
  for (int i = inner_start; i + 1 < len; i++) {
    if (data[i] == '\n' || data[i] == '\r')
      return NULL;
    if (data[i] == '\\' && data[i + 1] == '|') {
      i++;
      continue;
    }
    if (data[i] == '[' && data[i + 1] == '[')
      return NULL;  // the link starting there gets matched on its own
    if (data[i] == ']' && data[i + 1] == ']') {
      closing = i;
      break;
    }
  }
  if (closing <= inner_start)
    return NULL;

  // [[target#subpath|alias]] - the first `|` (or `\|`) ends the target part,
  // the first `#` in it starts the subpath.
  int pipe = -1, alias_start = -1;
  for (int i = inner_start; i < closing; i++) {
    if (data[i] == '|') {
      pipe = (i > inner_start && data[i - 1] == '\\') ? i - 1 : i;
      alias_start = i + 1;
      break;
    }
  }
  int target_part_end = pipe >= 0 ? pipe : closing;
  int hash = -1;
  for (int i = inner_start; i < target_part_end; i++) {
    if (data[i] == '#') {
      hash = i;
      break;
    }
  }

  cmark_node *node = cmark_node_new_with_mem(CMARK_NODE_WIKILINK, parser->mem);
  cmark_node_set_syntax_extension(node, self);
  wikilink_data *link = (wikilink_data *)parser->mem->calloc(1, sizeof(wikilink_data));
  link->is_embed = is_embed;
  set_part(parser->mem, inline_parser, &link->parts[CMARK_GFM_WIKILINK_TARGET],
           inner_start, hash >= 0 ? hash : target_part_end);
  if (hash >= 0)
    set_part(parser->mem, inline_parser, &link->parts[CMARK_GFM_WIKILINK_SUBPATH],
             hash + 1, target_part_end);
  if (pipe >= 0)
    set_part(parser->mem, inline_parser, &link->parts[CMARK_GFM_WIKILINK_ALIAS],
             alias_start, closing);
  node->as.opaque = link;

  node->start_line = node->end_line = cmark_inline_parser_get_line(inline_parser);
  node->start_column = cmark_inline_parser_get_column(inline_parser);
  cmark_inline_parser_set_offset(inline_parser, closing + 1);
  node->end_column = cmark_inline_parser_get_column(inline_parser);
  cmark_inline_parser_set_offset(inline_parser, closing + 2);
  return node;
}

static wikilink_data *get_data(cmark_node *node) {
  if (node == NULL || node->type != CMARK_NODE_WIKILINK)
    return NULL;
  return (wikilink_data *)node->as.opaque;
}

const char *cmark_gfm_extensions_get_wikilink_part(cmark_node *node,
                                                   cmark_gfm_wikilink_part part) {
  wikilink_data *link = get_data(node);
  return link ? link->parts[part].text : NULL;
}

int cmark_gfm_extensions_get_wikilink_part_columns(cmark_node *node,
                                                   cmark_gfm_wikilink_part part,
                                                   int *start_column,
                                                   int *end_column) {
  wikilink_data *link = get_data(node);
  if (!link || !link->parts[part].text)
    return 0;
  *start_column = link->parts[part].start_column;
  *end_column = link->parts[part].end_column;
  return 1;
}

int cmark_gfm_extensions_get_wikilink_is_embed(cmark_node *node) {
  wikilink_data *link = get_data(node);
  return link ? link->is_embed : 0;
}

// The text a reader sees: the alias, or the target and the subpath.
static void put_display_text(cmark_strbuf *buf, wikilink_data *link) {
  const char *target = link->parts[CMARK_GFM_WIKILINK_TARGET].text;
  const char *subpath = link->parts[CMARK_GFM_WIKILINK_SUBPATH].text;
  const char *alias = link->parts[CMARK_GFM_WIKILINK_ALIAS].text;
  if (alias && *alias) {
    cmark_strbuf_puts(buf, alias);
  } else if (subpath) {
    if (*target) {
      cmark_strbuf_puts(buf, target);
      cmark_strbuf_puts(buf, " > ");
    }
    cmark_strbuf_puts(buf, subpath);
  } else {
    cmark_strbuf_puts(buf, target);
  }
}

static void free_data(cmark_syntax_extension *extension, cmark_mem *mem,
                      cmark_node *node) {
  wikilink_data *link = get_data(node);
  if (!link)
    return;
  for (int i = 0; i < 3; i++)
    if (link->parts[i].text)
      mem->free(link->parts[i].text);
  mem->free(link);
}

static const char *get_type_string(cmark_syntax_extension *extension,
                                   cmark_node *node) {
  return node->type == CMARK_NODE_WIKILINK ? "wikilink" : "<unknown>";
}

static int can_contain(cmark_syntax_extension *extension, cmark_node *node,
                       cmark_node_type child_type) {
  return false;
}

static void commonmark_render(cmark_syntax_extension *extension,
                              cmark_renderer *renderer, cmark_node *node,
                              cmark_event_type ev_type, int options) {
  wikilink_data *link = get_data(node);
  if (ev_type != CMARK_EVENT_ENTER || !link)
    return;
  cmark_strbuf buf = CMARK_BUF_INIT(renderer->mem);
  cmark_strbuf_puts(&buf, link->is_embed ? "![[" : "[[");
  cmark_strbuf_puts(&buf, link->parts[CMARK_GFM_WIKILINK_TARGET].text);
  if (link->parts[CMARK_GFM_WIKILINK_SUBPATH].text) {
    cmark_strbuf_putc(&buf, '#');
    cmark_strbuf_puts(&buf, link->parts[CMARK_GFM_WIKILINK_SUBPATH].text);
  }
  if (link->parts[CMARK_GFM_WIKILINK_ALIAS].text) {
    cmark_strbuf_putc(&buf, '|');
    cmark_strbuf_puts(&buf, link->parts[CMARK_GFM_WIKILINK_ALIAS].text);
  }
  cmark_strbuf_puts(&buf, "]]");
  renderer->out(renderer, node, (const char *)buf.ptr, false, LITERAL);
  cmark_strbuf_free(&buf);
}

static void plaintext_render(cmark_syntax_extension *extension,
                             cmark_renderer *renderer, cmark_node *node,
                             cmark_event_type ev_type, int options) {
  wikilink_data *link = get_data(node);
  if (ev_type != CMARK_EVENT_ENTER || !link)
    return;
  cmark_strbuf buf = CMARK_BUF_INIT(renderer->mem);
  put_display_text(&buf, link);
  renderer->out(renderer, node, (const char *)buf.ptr, false, NORMAL);
  cmark_strbuf_free(&buf);
}

static void html_render(cmark_syntax_extension *extension,
                        cmark_html_renderer *renderer, cmark_node *node,
                        cmark_event_type ev_type, int options) {
  wikilink_data *link = get_data(node);
  if (ev_type != CMARK_EVENT_ENTER || !link)
    return;
  cmark_strbuf *html = renderer->html;
  cmark_strbuf display = CMARK_BUF_INIT(html->mem);
  put_display_text(&display, link);
  cmark_strbuf_puts(html, "<a class=\"wikilink\" href=\"");
  houdini_escape_href(html, (const uint8_t *)link->parts[CMARK_GFM_WIKILINK_TARGET].text,
                      (bufsize_t)strlen(link->parts[CMARK_GFM_WIKILINK_TARGET].text));
  cmark_strbuf_puts(html, "\">");
  houdini_escape_html0(html, display.ptr, display.size, 0);
  cmark_strbuf_puts(html, "</a>");
  cmark_strbuf_free(&display);
}

cmark_syntax_extension *create_wikilink_extension(void) {
  cmark_syntax_extension *ext = cmark_syntax_extension_new("wikilink");
  cmark_llist *special_chars = NULL;

  cmark_syntax_extension_set_get_type_string_func(ext, get_type_string);
  cmark_syntax_extension_set_can_contain_func(ext, can_contain);
  cmark_syntax_extension_set_commonmark_render_func(ext, commonmark_render);
  cmark_syntax_extension_set_plaintext_render_func(ext, plaintext_render);
  cmark_syntax_extension_set_html_render_func(ext, html_render);
  cmark_syntax_extension_set_opaque_free_func(ext, free_data);
  CMARK_NODE_WIKILINK = cmark_syntax_extension_add_node(1);

  cmark_syntax_extension_set_match_inline_func(ext, match);

  cmark_mem *mem = cmark_get_default_mem_allocator();
  special_chars = cmark_llist_append(mem, special_chars, (void *)'[');
  special_chars = cmark_llist_append(mem, special_chars, (void *)'!');
  cmark_syntax_extension_set_special_inline_chars(ext, special_chars);

  return ext;
}

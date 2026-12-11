#include "tree_sitter_highlighter.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "../../../lib/tree-sitter/lib/src/tree.h"
#include "../../environnement/constants.h"
#include "../../environnement/global_variables.h"
#include "../../utils/logger.h"
#include "tree_query.h"

// TS-20: recursion depth cap for injection highlighting. Bundled injection
// chains are <= 2-3 deep (markdown -> markdown_inline/html, lua -> c, ...),
// so 8 never bites legitimate content; it bounds self-referential/cyclic
// user queries (injection content covering the whole buffer, same language),
// which otherwise recurse until the stack dies.
#define MAX_INJECTION_DEPTH 8


void executeHighlightQuery(TSQuery* query, TSQueryCursor* qcursor, char* lang_id, HighlightThemeList theme_list,
                           Cursor cursor, WindowHighlightDescriptor* highlight_descriptor, int injection_depth);


void saveCaptureToHighlightDescriptor(HighlightThemeList theme_list, Cursor tmp, TSNode node, const char* result,
                                      WindowHighlightDescriptor* highlight_descriptor, uint16_t priority) {
  if (result == NULL) {
    return;
  }

  attr_t attr = A_NORMAL;
  NCURSES_PAIRS_T color = DEFAULT_COLOR_PAIR;

  bool found = false;
  // Setup style for group found.
  for (int i = 0; i < theme_list.size; i++) {
    if (strcmp(theme_list.groups[i].group, result) == 0) {
      attr |= getAttrForTheme(theme_list.groups[i]);
      color = theme_list.groups[i].color_n;

      found = true;
      break;
    }
  }

  if (found == false) {
    // Quit if a query was found, but not theme for this group was found.
    // fprintf(stderr, "      || No theme found for capture %s  || \n", result);
    return;
  }

  TSPoint start_point = ts_node_start_point(node);
  TSPoint end_point = ts_node_end_point(node);

  Cursor begin_cursor = moveRight(byteCursorToCursor(tmp, start_point.row, start_point.column));
  Cursor end_cursor = byteCursorToCursor(tmp, end_point.row, end_point.column);
  whd_insertDescriptor(highlight_descriptor, begin_cursor, end_cursor, color, attr, priority + 1, false,
                       LINE_MARKER_NONE, NULL);
}


void executeInjectionHighlightQuery(Cursor cursor, WindowHighlightDescriptor* highlight_descriptor,
                                    InjectionDescriptor* injection, int injection_depth) {
  // TS-20: depth cap -- see MAX_INJECTION_DEPTH. A cyclic query recursed
  // arbitrarily deep here (executeHighlightQuery -> injection -> re-parse the
  // whole buffer -> same match -> ...) -> stack overflow.
  if (injection_depth >= MAX_INJECTION_DEPTH) {
    return;
  }

  // Avoid printing logs for injection parser.
  LogLevel tmp = getNotificationThreshold();
  setNotificationThreshold(LOG_CRITICAL);
  ParserContainer* injected_parser = getParserForLanguage(&parsers, injection->lang_id);
  setNotificationThreshold(tmp);

  if (injected_parser == NULL) {
    return;
  }
  TSRange injected_range;
  injected_range.start_byte = ts_node_start_byte(injection->content_node);
  injected_range.end_byte = ts_node_end_byte(injection->content_node);
  injected_range.start_point = ts_node_start_point(injection->content_node);
  injected_range.end_point = ts_node_end_point(injection->content_node);
  ts_parser_set_included_ranges(injected_parser->parser, &injected_range, 1);

  PayloadInternalReader reader_payload;
  reader_payload.cursor = cursor;

  TSInput input;
  input.encoding = TSInputEncodingUTF8;
  input.read = internalReaderForTree;
  input.payload = &reader_payload;

  TSTree* injected_tree = ts_parser_parse(injected_parser->parser, NULL, input);

  // TS-01: included_ranges is a PERSISTENT property of the shared cached
  // parser -- without this reset the next file of the injected language would
  // parse inside THIS injection's byte window (truncated tree, lost
  // highlights; if the stale window lies past the new file's end, the input
  // reader walks past EOF -> debug assert abort). Reset to the whole buffer
  // immediately after the injected parse. Placed here -- before the nested
  // executeHighlightQuery below, which can load a parser and realloc
  // parsers.list (dangling injected_parser) -- and safe for the queries:
  // they run over the already-built tree, not the parser's ranges.
  ts_parser_set_included_ranges(injected_parser->parser, NULL, 0);

  TSQueryCursor* injected_qcursor = ts_query_cursor_new();
  ts_query_cursor_set_point_range(injected_qcursor, injected_range.start_point, injected_range.end_point);

  ts_query_cursor_exec(injected_qcursor, injected_parser->queries, ts_tree_root_node(injected_tree));

  // TS-02: pass the language id (stable: owned by the caller's
  // InjectionDescriptor), NOT &injected_parser->regex_map -- a pointer into
  // the realloc-able parsers.list array dangles if a deeper injection loads
  // another parser mid-loop.
  executeHighlightQuery(injected_parser->queries, injected_qcursor, injection->lang_id,
                        injected_parser->theme_list, cursor, highlight_descriptor, injection_depth + 1);

  ts_query_cursor_delete(injected_qcursor);
  ts_tree_delete(injected_tree);
}

void executeHighlightQuery(TSQuery* query, TSQueryCursor* qcursor, char* lang_id, HighlightThemeList theme_list,
                           Cursor cursor, WindowHighlightDescriptor* highlight_descriptor, int injection_depth) {
  Cursor tmp = cursor;

  TSQueryMatch query_match;
  InjectionDescriptor injection;

  // TS-02: ParserContainers live in a realloc-able array (parsers.list); an
  // injection match below can load a new parser (getParserForLanguage ->
  // addParserToParserList -> realloc), which frees the old array and dangles
  // any pointer into it -- notably &parser->regex_map handed to the predicate
  // evaluator (#match?/#eq? -> UAF read+write). So never hold a list-internal
  // pointer across a call that can load a parser: key on lang_id (owned by
  // TS_Data / the InjectionDescriptor, never by the list) and re-fetch the
  // container after every such call.
  ParserContainer* parser = getParserForLanguage(&parsers, lang_id);
  assert(parser != NULL);
  RegexMap* regex_map = &parser->regex_map;

  while (TSQueryCursorNextMatchWithPredicates(&tmp, query, qcursor, &query_match, regex_map, &injection)) {

    // highlight matches
    for (int index = 0; index < query_match.capture_count; index++) {
      TSNode node = query_match.captures[index].node;

      uint32_t size = 0;
      const char* result = ts_query_capture_name_for_id(query, query_match.captures[index].index, &size);

      // TS-20: compute in uint32_t and clamp -- capture_index + depth*1000
      // overflows uint16_t at depth >= 66 (66 000 > 65 535) -> attribute
      // layering errors. The depth cap keeps this theoretical; the clamp makes
      // the wrap impossible regardless.
      uint32_t raw_priority = (uint32_t)injection_depth * 1000 + query_match.captures[index].index;
      uint16_t priority = raw_priority > UINT16_MAX ? UINT16_MAX : (uint16_t)raw_priority;
      // If a capture.
      saveCaptureToHighlightDescriptor(theme_list, tmp, node, result, highlight_descriptor, priority);
    }

    // highlight injection
    if (injection_isActive(&injection)) {
      executeInjectionHighlightQuery(cursor, highlight_descriptor, &injection, injection_depth);

      // TS-02: this call may have loaded a parser -> realloc(parsers.list) ->
      // regex_map may dangle; re-fetch before the next predicate evaluation.
      parser = getParserForLanguage(&parsers, lang_id);
      assert(parser != NULL);
      regex_map = &parser->regex_map;
    }
  }
}


void TS_highlightCurrentFile(TS_Data* highlight_data, WINDOW* ftw, int screen_x, int screen_y, Cursor cursor,
                             WindowHighlightDescriptor* highlight_descriptor) {
  if (highlight_data->is_active == false) {
    return;
  }

  clock_t t;
  t = clock();

  // setup parser to iterate on captures
  ParserContainer* parser = getParserForLanguage(&parsers, highlight_data->lang_id);
  assert(parser != NULL);

  int width = getmaxx(ftw);
  int height = getmaxy(ftw);


  // Setup cursor range
  TSQueryCursor* qcursor = ts_query_cursor_new();
  TSPoint begin;
  begin.row = screen_y - 1;
  begin.column = screen_x - 1;
  TSPoint end;
  // TS-04: point ranges are HALF-OPEN [start, end) -- a capture is skipped
  // when its start point >= end (vendored query.c:4585-4592). screen_y is the
  // 1-based top visible line, so the visible rows are [screen_y-1,
  // screen_y+height-2] in 0-based tree coordinates: the old end.row
  // (screen_y + height - 2) stopped AT the last visible row instead of one
  // past it, filtering every capture on that row whose start reached
  // (end.row, screen_x + width). The range columns are SCREEN (character)
  // columns while tree-sitter point columns are BYTE offsets, so a
  // multi-byte-heavy last row pushed tokens past end.column -> unhighlighted.
  // end.row = screen_y + height - 1 covers through the last visible row; with
  // half-open rows, every covered node has start.row < end.row, so the
  // lexicographic point compare short-circuits on the row and end.column
  // (over-wide, char-based) can no longer filter a visible token.
  end.row = screen_y + height - 1;
  end.column = screen_x + width;
  ts_query_cursor_set_point_range(qcursor, begin, end);

  ts_query_cursor_exec(qcursor, parser->queries, ts_tree_root_node(highlight_data->tree));

  // execute the query search.
  // TS-02: pass highlight_data->lang_id (stable, owned by TS_Data) so the
  // loop can re-fetch the container instead of holding &parser->regex_map
  // (a pointer into the realloc-able parsers.list array) across an
  // injection-triggered parser load.
  executeHighlightQuery(parser->queries, qcursor, highlight_data->lang_id, parser->theme_list, cursor,
                        highlight_descriptor, 0);

  ts_query_cursor_delete(qcursor);
  t = clock() - t;
  double time_taken = ((double)t) / CLOCKS_PER_SEC * 1000; // in millis

  //  fprintf(stderr, "highlight() took %f millis to execute part of check for highlight. \n", time_taken);
}

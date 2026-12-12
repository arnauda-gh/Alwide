#ifndef NCURSES_HANDLER_H
#define NCURSES_HANDLER_H
#include <ncurses.h>
#include <wchar.h>

/* Determine if the system's ncurses library supports extended color features (ncurses 6.1+) */
#if defined(NCURSES_VERSION_MAJOR) &&                                                                                  \
  (NCURSES_VERSION_MAJOR > 6 || (NCURSES_VERSION_MAJOR == 6 && NCURSES_VERSION_MINOR >= 1))
#define AL_HAS_EXTENDED_NCURSES_COLORS 1
#else
#define AL_HAS_EXTENDED_NCURSES_COLORS 0
#endif

#include "../data-management/file_management.h"
#include "../data-management/file_structure.h"
#include "../io-management/io_explorer.h"
#include "highlight.h"
#include "windows/gui_entities.h"

#define TIME_OUT_DELAY 20


/* TM-08: terminal state is only restored on the NORMAL exit path
 * (finalizeTerminal in editor_destroy.c). On an abnormal exit the host
 * terminal keeps everything gui_initNCurses enabled: all-motion mouse
 * tracking (?1003h ?1006h), bracketed paste (?2004h), hidden cursor,
 * alternate screen and the kitty keyboard flags — every subsequent
 * click/scroll then emits escape sequences into the shell until
 * `reset`/`stty sane`. This two-phase guard restores the modes on ANY exit:
 *
 *   term_captureTerminalModes()    — BEFORE initscr(): tcgetattr captures the
 *                                    shell's termios (ncurses rewrites it, and
 *                                    endwin()'s internal copy is unreachable
 *                                    from a signal handler);
 *   term_activateTerminalRestore() — AFTER initscr(): ncurses installs its own
 *                                    SIGTERM/SIGINT handlers there (endwin +
 *                                    exit(1) — verified empirically; endwin
 *                                    does NOT disable the app-level mouse/
 *                                    paste/kitty modes), so our handlers must
 *                                    replace them post-initscr. They write the
 *                                    disable sequences via write(2) and restore
 *                                    the captured termios (both
 *                                    async-signal-safe; ncurses endwin() is
 *                                    NOT), then re-raise under the default
 *                                    disposition (SA_RESETHAND: abort/core/
 *                                    exit-code semantics preserved). atexit
 *                                    covers exit() paths that never ran
 *                                    finalizeTerminal (e.g. the OOM abort). */
void term_captureTerminalModes(void);
void term_activateTerminalRestore(void);


////// -------------- WINDOWS MANAGEMENTS --------------

void gui_initGUIContext(gui_Context* gui_context);

void gui_initNCurses(gui_Context* gui_context);

void gui_setFocus(gui_Context* gui_context, WINDOW* w);

void gui_resetFocus(gui_Context* gui_context);

////// -------------- PRINT FUNCTIONS --------------

void gui_repaintGUI(gui_Context* gui_context, WindowHighlightDescriptor* highlight_descriptor, ExplorerFolder* explorer,
                    FileContainer* files, int file_count, int current_file);


LineMarker gui_getMarkerForCurrentLine(int row, WindowHighlightDescriptor* highlight_descriptor, int whd_offset,
                                       void** diagnostic);

void gui_updateEDW(gui_Context* gui_context);

void gui_updateFEW(gui_Context* gui_context);

void gui_updateOFW(gui_Context* gui_context);

void gui_updateGUI(gui_Context* gui_context);

bool gui_doesGUINeedRepaint(gui_Context* gui_context);

////// -------------- UTILS FUNCTIONS --------------

void moveScreenToMatchCursor(gui_Context* context, Cursor cursor, int* screen_x, int* screen_y, int tab_size);

void centerCursorOnScreen(gui_Context* context, Cursor cursor, int* screen_x, int* screen_y, int tab_size);

int getScreenXForCursor(Cursor cursor, int screen_x, int tab_size);

LineIdentifier getLineIdForScreenX(LineIdentifier line_id, int screen_x, int x_click, int tab_size);

void setDesiredColumn(Cursor cursor, int* desired_column);


#endif // NCURSES_HANDLER_H

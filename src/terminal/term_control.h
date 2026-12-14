#ifndef TERM_CONTROL_H
#define TERM_CONTROL_H

/* ---------------------------------------------------------------------------
 * Terminal mode control — owns every piece of state gui_initNCurses hands to
 * The host terminal, and guarantees it is given back on ANY exit path.
 *
 * Two-phase lifecycle (order matters):
 *
 * Term_captureTerminalModes() — BEFORE initscr(): tcgetattr captures the
 * Shell's termios (ncurses rewrites it, and
 * Endwin()'s internal copy is unreachable
 * From a signal handler).
 *
 * Term_enableInputModes() — normal startup: mouse tracking (all
 * Motion + SGR), bracketed paste, beam
 * Cursor. Raw escape sequences on stdout.
 *
 * Term_activateTerminalRestore() — AFTER initscr(): ncurses installs its
 * Own SIGTERM/SIGINT handlers there
 * (endwin + exit(1) — which do NOT disable
 * The app-level modes), so our handlers
 * Must replace them post-initscr. They
 * Write the disable sequences via write(2)
 * And restore the captured termios (both
 * Async-signal-safe; ncurses endwin() is
 * NOT), then re-raise under the default
 * Disposition (SA_RESETHAND: abort/core/
 * Exit-code semantics preserved). atexit
 * Covers exit() paths that never ran the
 * Normal teardown (e.g. an OOM abort).
 *
 * Term_disableInputModes() — normal shutdown: the mirror of enable.
 * ------------------------------------------------------------------------ */

void term_captureTerminalModes(void);
void term_enableInputModes(void);
void term_activateTerminalRestore(void);
void term_disableInputModes(void);

#endif /* TERM_CONTROL_H */

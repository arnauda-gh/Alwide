#ifndef TERM_CONTROL_H
#define TERM_CONTROL_H

/* ---------------------------------------------------------------------------
 * Terminal mode control — owns every piece of state gui_initNCurses hands to
 * the host terminal, and guarantees it is given back on ANY exit path.
 *
 * Two-phase lifecycle (order matters):
 *
 *   term_captureTerminalModes()    — BEFORE initscr(): tcgetattr captures the
 *                                    shell's termios (ncurses rewrites it, and
 *                                    endwin()'s internal copy is unreachable
 *                                    from a signal handler).
 *
 *   term_enableInputModes()        — normal startup: mouse tracking (all
 *                                    motion + SGR), bracketed paste, beam
 *                                    cursor. Raw escape sequences on stdout.
 *
 *   term_activateTerminalRestore() — AFTER initscr(): ncurses installs its
 *                                    own SIGTERM/SIGINT handlers there
 *                                    (endwin + exit(1) — which do NOT disable
 *                                    the app-level modes), so our handlers
 *                                    must replace them post-initscr. They
 *                                    write the disable sequences via write(2)
 *                                    and restore the captured termios (both
 *                                    async-signal-safe; ncurses endwin() is
 *                                    NOT), then re-raise under the default
 *                                    disposition (SA_RESETHAND: abort/core/
 *                                    exit-code semantics preserved). atexit
 *                                    covers exit() paths that never ran the
 *                                    normal teardown (e.g. an OOM abort).
 *
 *   term_disableInputModes()       — normal shutdown: the mirror of enable.
 * ------------------------------------------------------------------------ */

void term_captureTerminalModes(void);
void term_enableInputModes(void);
void term_activateTerminalRestore(void);
void term_disableInputModes(void);

#endif /* TERM_CONTROL_H */

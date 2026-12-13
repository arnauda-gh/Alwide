#include "term_control.h"

#include <ncurses.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

/* Shell termios captured before initscr() rewrites the modes. */
static struct termios saved_termios;
static bool termios_saved = false;
/* Re-entrancy guard: a signal landing while the atexit restore runs must not
 * double-restore (SA_RESETHAND already disarms our disposition anyway). */
static volatile sig_atomic_t restore_running = 0;

/* Disable exactly what gui_initNCurses enables: all-motion SGR mouse
 * (?1003h ?1006h), bracketed paste (?2004h), hidden cursor (curs_set(0)),
 * alternate screen (initscr), beam cursor (\033[5 q -> \033[0 q) and the
 * kitty keyboard flags (=1u -> 0u). write(2) only: async-signal-safe. */
static void term_writeRestoreSequences(void) {
  static const char restore[] = "\033[?1003l\033[?1006l\033[?2004l\033[?25h\033[?1049l\033[0 q\033[0u";
  ssize_t written = write(STDOUT_FILENO, restore, sizeof(restore) - 1);
  (void)written;
}

static void term_restoreTerminal(void) {
  term_writeRestoreSequences();
  if (termios_saved) {
    /* tcsetattr is async-signal-safe (POSIX); TCSANOW: restore immediately. */
    tcsetattr(STDIN_FILENO, TCSANOW, &saved_termios);
  }
}

static void term_restoreAtExit(void) {
  if (restore_running != 0) {
    return;
  }
  restore_running = 1;
  term_restoreTerminal();
}

static void term_restoreSignal(int sig) {
  if (restore_running != 0) {
    return;
  }
  restore_running = 1;
  term_restoreTerminal();
  /* Preserve the fatal semantics (core dump / exit code): SA_RESETHAND reset
   * the disposition on entry, so re-raising hits the default action. */
  raise(sig);
}

void term_captureTerminalModes(void) {
  if (tcgetattr(STDIN_FILENO, &saved_termios) == 0) {
    termios_saved = true;
  }
}

/* App-level input modes, raw escape sequences on stdout (normal paths only —
 * the signal/atexit restore path uses term_writeRestoreSequences above). */
void term_enableInputModes(void) {
  printf("\033[?1003h\033[?1006h\033[?2004h\033[5 q");
}

void term_disableInputModes(void) {
  printf("\033[?1003l\033[?1006l\033[?2004l\033[0 q\n");
}

void term_activateTerminalRestore(void) {
  atexit(term_restoreAtExit);
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = term_restoreSignal;
  sa.sa_flags = SA_RESETHAND;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGSEGV, &sa, NULL);
  sigaction(SIGABRT, &sa, NULL);
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);
}

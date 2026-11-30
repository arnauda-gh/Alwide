#include "setup.h"
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "../utils/logger.h"
#include "../utils/tools.h"

void setupProgramEnvironnemnt() {
  signal(SIGPIPE, SIG_IGN);
#ifdef _SHOW_ERROR
  char log_path[PATH_MAX];
  if (getAlwideLogPath(log_path, sizeof(log_path))) {
    int log_fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (log_fd >= 0) {
      dup2(log_fd, STDERR_FILENO);
      if (log_fd > STDERR_FILENO) {
        close(log_fd);
      }
    }
  }

  setNotificationThreshold(LOG_DEBUG);

  char lsp_log_path[PATH_MAX];
  if (getAlwideLspLogPath(lsp_log_path, sizeof(lsp_log_path))) {
    int lsp_fd = open(lsp_log_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (lsp_fd >= 0) {
      close(lsp_fd);
    }
  }
#else
  FILE* f = fopen("/dev/null", "w");
  if (f != NULL) {
    dup2(fileno(f), STDERR_FILENO);
    fclose(f);
  }
#endif

  setlocale(LC_ALL, "");
  setlocale(LC_NUMERIC, "C");
}

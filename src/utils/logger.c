#include "logger.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "../terminal/windows/popups/notification_popup.h"

static LogLevel global_threshold = LOG_INFO;
static EditorContext* active_context = NULL;

/* CO-20: cap notifyUser-driven stderr growth (spam is within-session; the file is truncated per
 * session); past the cap, lines are suppressed with a one-shot note. Sanitizers write fd 2 directly. */
#define ALWIDE_LOG_MAX_BYTES (16U * 1024U * 1024U)
static size_t stderr_logged_bytes = 0;
static bool log_cap_notified = false;

static const char* level_to_str(LogLevel level) {
  switch (level) {
    case LOG_DEBUG:
      return "DEBUG";
    case LOG_INFO:
      return "INFO";
    case LOG_WARNING:
      return "WARNING";
    case LOG_ERROR:
      return "ERROR";
    case LOG_CRITICAL:
      return "CRITICAL";
    default:
      return "UNKNOWN";
  }
}

void setNotificationThreshold(LogLevel level) { global_threshold = level; }

LogLevel getNotificationThreshold() { return global_threshold; }

void setActiveContext(EditorContext* ctx) { active_context = ctx; }

void notifyUser(EditorContext* ctx, LogLevel level, const char* format, ...) {
  char message[1024];
  va_list args;
  va_start(args, format);
  vsnprintf(message, sizeof(message), format, args);
  va_end(args);

  // 1. Log to stderr (logs.txt)
  time_t now = time(NULL);
  struct tm* tm_info = localtime(&now);
  char time_str[26];
  strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", tm_info);

  size_t msg_len = strlen(message); /* post-vsnprintf: actual written length */
  if (stderr_logged_bytes + msg_len + 64 < ALWIDE_LOG_MAX_BYTES) {
    fprintf(stderr, "[%s] %s - %s\n", level_to_str(level), time_str, message);
    fflush(stderr);
    stderr_logged_bytes += msg_len + 64; /* line overhead (level/timestamp) */
  }
  else if (!log_cap_notified) {
    log_cap_notified = true;
    fprintf(stderr,
            "[LOG] alwide.log notification cap (%u bytes) reached; further log "
            "lines suppressed for this session.\n",
            ALWIDE_LOG_MAX_BYTES);
    fflush(stderr);
  }

  // 2. Visual notification if above threshold
  if (ctx == NULL) {
    ctx = active_context;
  }
  if (level >= global_threshold && ctx != NULL) {
    gui_openNotificationPopup(ctx, message, level);
  }
}

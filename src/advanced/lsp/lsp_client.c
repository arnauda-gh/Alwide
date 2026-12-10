#include "lsp_client.h"

#ifdef __linux__
#include <sys/prctl.h>
#endif

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/poll.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "../../utils/logger.h"
#include "../../utils/tools.h"


//////// ---------------- JSON TOOLS ---------------------

void printToStdioJSON(cJSON* json) {
  char* text = cJSON_Print(json);
  printf("%s\n", text);
  free(text);
}


//////// --------------- Low Layer JSON-RPC --------------------------


void LSP_resetServerStruct(LSP_Server* server) {
  memset(server, 0, sizeof(*server));
  server->pid = -1;
  server->inpipefd[0] = -1;
  server->inpipefd[1] = -1;
  server->outpipefd[0] = -1;
  server->outpipefd[1] = -1;
  server->position_encoding = LSP_POSITION_ENCODING_UTF16;
}

// https://stackoverflow.com/questions/6171552/popen-simultaneous-read-and-write
bool LSP_openLSPServer(const char* name, char* const* command_args, const char* language, LSP_Server* server) {
  LSP_resetServerStruct(server);

  if (name == NULL || name[0] == '\0' || language == NULL) {
    return false;
  }

  char* path = whereis(name);
  if (path == NULL) {
    notifyUser(NULL, LOG_WARNING, "LSP server : '%s' wasn't found ! LSP abort for language %s", name, language);
    return false;
  }

  size_t argc = 0;
  if (command_args != NULL) {
    while (command_args[argc] != NULL) {
      argc++;
    }
  }

  char** argv = calloc(argc + 2, sizeof(char*));
  if (argv == NULL) {
    free(path);
    return false;
  }
  argv[0] = path;
  for (size_t i = 0; i < argc; i++) {
    argv[i + 1] = command_args[i];
  }
  argv[argc + 1] = NULL;

  char err_log_path[PATH_MAX];
#ifdef _SHOW_ERROR
  if (!getAlwideLspLogPath(err_log_path, sizeof(err_log_path))) {
    snprintf(err_log_path, sizeof(err_log_path), "/dev/null");
  }
#else
  snprintf(err_log_path, sizeof(err_log_path), "/dev/null");
#endif

  snprintf(server->name, sizeof(server->name), "%s", name);
  snprintf(server->language, sizeof(server->language), "%s", language);

  pthread_mutex_init(&server->pending_lock, NULL);
  server->lock_initialized = true;

  // Create pipe in the 2 directions.
  if (pipe(server->inpipefd) != 0 || pipe(server->outpipefd) != 0) {
    goto fail;
  }

  server->pid = fork();
  if (server->pid < 0) {
    goto fail;
  }
  if (server->pid == 0) {
    // Child
    setpgid(0, 0);

    // Bind Stdin/Stdout on pipes.
    dup2(server->outpipefd[0], STDIN_FILENO);
    dup2(server->inpipefd[1], STDOUT_FILENO);

    // Redirect stderr without spawning a shell.
    int err_fd = -1;
#ifdef _SHOW_ERROR
    err_fd = open(err_log_path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW, 0600);
    if (err_fd < 0) {
      err_fd = open("/dev/null", O_WRONLY);
    }
#else
    err_fd = open("/dev/null", O_WRONLY);
#endif
    if (err_fd >= 0) {
      dup2(err_fd, STDERR_FILENO);
      if (err_fd > STDERR_FILENO) {
        close(err_fd);
      }
    }

#ifdef __linux__
    // ask kernel to deliver SIGTERM in case the parent dies
    prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif

    // Close unused pipe ends (and originals duplicated onto stdio).
    if (server->outpipefd[0] > STDERR_FILENO) {
      close(server->outpipefd[0]);
    }
    if (server->outpipefd[1] > STDERR_FILENO) {
      close(server->outpipefd[1]);
    }
    if (server->inpipefd[0] > STDERR_FILENO) {
      close(server->inpipefd[0]);
    }
    if (server->inpipefd[1] > STDERR_FILENO) {
      close(server->inpipefd[1]);
    }

    execvp(path, argv);
    _exit(127);
  }
  // Ensure the child is in its own process group from the parent side too, closing the race before exec/kill.
  setpgid(server->pid, server->pid);

  // close unused pipe ends
  close(server->outpipefd[0]);
  server->outpipefd[0] = -1;
  close(server->inpipefd[1]);
  server->inpipefd[1] = -1;

  free(argv);
  free(path);
  return true;

fail:
  free(argv);
  free(path);
  for (int i = 0; i < 2; i++) {
    if (server->inpipefd[i] >= 0) {
      close(server->inpipefd[i]);
      server->inpipefd[i] = -1;
    }
    if (server->outpipefd[i] >= 0) {
      close(server->outpipefd[i]);
      server->outpipefd[i] = -1;
    }
  }
  if (server->lock_initialized) {
    pthread_mutex_destroy(&server->pending_lock);
    server->lock_initialized = false;
  }
  return false;
}


static void freePendingPackets(LSP_Server* server) {
  LSP_PendingPacket* curr = server->pending_packets;
  while (curr != NULL) {
    LSP_PendingPacket* tmp = curr;
    curr = curr->next;
    free(tmp->method);
    free(tmp->params);
    free(tmp->coalesce_key); // LSP-07
    free(tmp);
  }
  server->pending_packets = NULL;
}

// LSP-08: full server-death handling, called from every path that detects a
// dead or unresponsive server (pipe EOF/error, LSP-02 read deadline, failed
// write, rejected initialize). Beyond the legacy flag/queue cleanup it now:
//   1. frees every pending response context — hover/goto/completion payloads
//      ride on those contexts and would otherwise leak for the rest of the
//      session, since a dead server never answers them anymore,
//   2. logs a greppable "LSP-08" death marker (stderr → alwide.log in debug
//      builds),
//   3. reaps the child (waitpid WNOHANG) so a crashed server never lingers as
//      a zombie. A child that is still alive (the LSP-02 deadline path marks a
//      wedged-but-running server dead) is left to the respawn path, which
//      kills + reaps it via LSP_closeLSPServer. On a successful reap the pid
//      is cleared so a later LSP_closeLSPServer can never signal a recycled
//      pid.
static void markServerDead(LSP_Server* server) {
  if (!server->lock_initialized) {
    return;
  }
  pid_t dead_pid;
  pthread_mutex_lock(&server->pending_lock);
  server->is_dead = true;
  server->is_init_done = false;
  freePendingPackets(server);
  LSP_clearResponseContext(server);
  dead_pid = server->pid;
  pthread_mutex_unlock(&server->pending_lock);

  fprintf(stderr, "LSP-08: LSP server for language '%s' (pid %d) marked dead.\n", server->language, (int)dead_pid);

  if (dead_pid > 0) {
    int status;
    if (waitpid(dead_pid, &status, WNOHANG) == dead_pid) {
      pthread_mutex_lock(&server->pending_lock);
      server->pid = -1;
      pthread_mutex_unlock(&server->pending_lock);
      fprintf(stderr, "LSP-08: reaped dead LSP server pid %d.\n", (int)dead_pid);
    }
  }
}

void LSP_closeLSPServer(LSP_Server* server) {
  if (server->pid > 0) {
    // Kill the process group first so any blocked read/write on the pipes wakes up immediately
    // before we acquire pending_lock or join init_thread.
    if (kill(-server->pid, SIGKILL) != 0) {
      kill(server->pid, SIGKILL);
    }
    int status;
    while (waitpid(server->pid, &status, 0) == -1 && errno == EINTR) {
    }
  }

  if (server->lock_initialized) {
    pthread_mutex_lock(&server->pending_lock);
    server->is_closing = true;
    pthread_mutex_unlock(&server->pending_lock);
  }

  if (server->has_init_thread) {
    pthread_join(server->init_thread, NULL);
    server->has_init_thread = false;
  }

  server->pid = -1;

  if (server->inpipefd[0] >= 0) {
    close(server->inpipefd[0]);
    server->inpipefd[0] = -1;
  }
  if (server->outpipefd[1] >= 0) {
    close(server->outpipefd[1]);
    server->outpipefd[1] = -1;
  }

  cJSON_Delete(server->init_result);
  server->init_result = NULL;
  LSP_clearResponseContext(server);

  if (server->lock_initialized) {
    pthread_mutex_lock(&server->pending_lock);
    freePendingPackets(server);
    pthread_mutex_unlock(&server->pending_lock);

    pthread_mutex_destroy(&server->pending_lock);
    server->lock_initialized = false;
  }

  if (server->on_type_trigger_chars != NULL) {
    for (int i = 0; i < server->on_type_trigger_chars_count; i++) {
      free(server->on_type_trigger_chars[i]);
    }
    free(server->on_type_trigger_chars);
    server->on_type_trigger_chars = NULL;
    server->on_type_trigger_chars_count = 0;
  }
}

bool LSP_isServerReady(LSP_Server* server) {
  if (server == NULL || !server->lock_initialized || server->pid == -1) {
    return false;
  }
  pthread_mutex_lock(&server->pending_lock);
  bool ready = server->is_init_done && !server->is_dead && !server->is_closing;
  pthread_mutex_unlock(&server->pending_lock);
  return ready;
}

LSP_PositionEncoding LSP_getPositionEncoding(LSP_Server* server) {
  if (server == NULL || !server->lock_initialized) {
    return LSP_POSITION_ENCODING_UTF16;
  }
  pthread_mutex_lock(&server->pending_lock);
  LSP_PositionEncoding encoding = server->position_encoding;
  pthread_mutex_unlock(&server->pending_lock);
  return encoding;
}

bool LSP_getServerSyncState(LSP_Server* server, bool* is_init_done, LSP_PositionEncoding* encoding, int* sync_kind) {
  if (server == NULL || !server->lock_initialized || server->pid == -1) {
    return false;
  }
  pthread_mutex_lock(&server->pending_lock);
  bool alive = !server->is_dead && !server->is_closing;
  if (alive) {
    *is_init_done = server->is_init_done;
    *encoding = server->position_encoding;
    *sync_kind = server->sync_kind;
  }
  pthread_mutex_unlock(&server->pending_lock);
  return alive;
}


void skipUntilContent(LSP_Server* server) {}

// LSP-07: hard bound on the number of packets buffered while the server is
// initializing. The pending queue used to grow without limit — one full-text
// textDocument/didChange per keystroke on a big file (MB-scale buffers during
// a slow rust-analyzer/jdtls cold-cache init) meant ~buffer-size growth per
// keystroke (OOM) and a stale-snapshot flood at flush time. didChange
// notifications are now coalesced per document URI (only the latest survives,
// see lsp_sendPacketEx), and any enqueue past this cap is dropped with a
// greppable "LSP-07" log line. 64 covers any realistic set of documents edited
// before a slow init completes, while bounding worst-case queued memory.
#define LSP_MAX_PENDING_PACKETS 64

#define LSP_MAX_PACKET_SIZE (64 * 1024 * 1024)
#define LSP_HEADER_LINE_MAX 512
#define LSP_HEADER_POLL_TIMEOUT_MS 1000
#define LSP_BODY_POLL_TIMEOUT_MS 2000

// LSP-02: absolute deadline shared by ALL phases of one LSP_readPacket call
// (header lines, oversized-body drain, brace scan, body read). The per-read
// poll timeouts above reset on every successful read, so a server that keeps
// trickling bytes (one byte inside each per-read window) would otherwise keep
// the caller — the main/UI thread — inside the read loop for hours, freezing
// the whole editor. Monotonic clock so system clock jumps can neither extend
// the deadline nor fire it early.
#define LSP_PACKET_READ_DEADLINE_MS 10000

static long long lspMonotonicMs(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long long)ts.tv_sec * 1000LL + (long long)ts.tv_nsec / 1000000LL;
}

// Milliseconds left before the absolute packet deadline; 0 means expired.
static int lspDeadlineRemainingMs(long long deadline_ms) {
  long long remaining = deadline_ms - lspMonotonicMs();
  if (remaining <= 0) {
    return 0;
  }
  return remaining > INT_MAX ? INT_MAX : (int)remaining;
}

static bool isFatalReadError(ssize_t r) {
  return r == 0 || (r < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK);
}

// Case-insensitive match of a header name against "Content-Length"
// (LSP header names are case-insensitive).
static bool isContentLengthHeaderName(const char* name, size_t name_len) {
  static const char expected[] = "Content-Length";
  const size_t expected_len = sizeof(expected) - 1;
  if (name_len != expected_len) {
    return false;
  }
  for (size_t i = 0; i < expected_len; i++) {
    char a = name[i];
    char b = expected[i];
    if (a >= 'A' && a <= 'Z') {
      a = (char)(a + ('a' - 'A'));
    }
    if (b >= 'A' && b <= 'Z') {
      b = (char)(b + ('a' - 'A'));
    }
    if (a != b) {
      return false;
    }
  }
  return true;
}

// Read one LF-terminated line from the server pipe, one byte at a time so
// that bytes belonging to the next packet are never consumed.
// The stored line excludes the trailing '\n' (a preceding '\r' is kept);
// bytes beyond bufsize - 1 are consumed but discarded so the stream stays
// aligned. Short reads are retried (multi-write servers), never abandoned.
// Every poll is capped by the absolute packet deadline (LSP-02).
// Returns:
//   >= 0 : number of bytes stored (buf is NUL-terminated)
//   -1   : poll timeout waiting for data (nothing consumed)
//   -2   : fatal read error or EOF (server marked dead)
//   -3   : line exceeded bufsize - 1 (consumed through '\n', discarded)
//   -4   : absolute packet deadline exceeded (server marked dead)
static int readServerLine(LSP_Server* server, char* buf, size_t bufsize, long long deadline_ms) {
  size_t index = 0;
  bool overflow = false;

  while (true) {
    int ms_left = lspDeadlineRemainingMs(deadline_ms);
    if (ms_left == 0) {
      fprintf(stderr, "LSP packet read deadline exceeded while reading headers.\n");
      markServerDead(server);
      return -4;
    }
    struct pollfd pfd = {.fd = server->inpipefd[0], .events = POLLIN};
    int pr = poll(&pfd, 1, ms_left < LSP_HEADER_POLL_TIMEOUT_MS ? ms_left : LSP_HEADER_POLL_TIMEOUT_MS);
    if (pr < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -1;
    }
    if (pr == 0) {
      // Per-read timeout: if the poll was capped by (and thus outlived) the
      // absolute deadline, the server is untrusted — mark it dead (LSP-02).
      if (lspDeadlineRemainingMs(deadline_ms) == 0) {
        fprintf(stderr, "LSP packet read deadline exceeded while reading headers.\n");
        markServerDead(server);
      }
      return -1;
    }

    char c;
    ssize_t n = read(server->inpipefd[0], &c, 1);
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
        continue;
      }
      markServerDead(server);
      return -2;
    }
    if (n == 0) {
      markServerDead(server);
      return -2;
    }

    if (c == '\n') {
      if (overflow) {
        return -3;
      }
      buf[index] = '\0';
      return (int)index;
    }
    if (!overflow) {
      if (index < bufsize - 1) {
        buf[index] = c;
        index++;
      } else {
        buf[bufsize - 1] = '\0';
        overflow = true;
      }
    }
    // else: overflow — consume and discard the rest of the oversized line.
  }
}

// Consume and discard exactly content_length body bytes so the stream stays
// aligned with the next packet. Returns true only if the whole body was
// drained; on a hard pipe error the server is marked dead. All polls are
// capped by the absolute packet deadline (LSP-02): an oversized body trickled
// in by a malicious server must not keep the caller blocked indefinitely.
static bool drainServerBody(LSP_Server* server, size_t content_length, long long deadline_ms) {
  char scratch[4096];
  size_t remaining = content_length;
  while (remaining > 0) {
    int ms_left = lspDeadlineRemainingMs(deadline_ms);
    if (ms_left == 0) {
      fprintf(stderr, "LSP packet read deadline exceeded while draining an oversized body.\n");
      markServerDead(server);
      return false;
    }
    struct pollfd pfd = {.fd = server->inpipefd[0], .events = POLLIN};
    int pr = poll(&pfd, 1, ms_left < LSP_HEADER_POLL_TIMEOUT_MS ? ms_left : LSP_HEADER_POLL_TIMEOUT_MS);
    if (pr < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    if (pr == 0) {
      // Not enough body available: the stream can't be trusted anymore. If
      // the poll was capped by (and thus outlived) the absolute deadline,
      // mark the server dead as well (LSP-02).
      if (lspDeadlineRemainingMs(deadline_ms) == 0) {
        fprintf(stderr, "LSP packet read deadline exceeded while draining an oversized body.\n");
        markServerDead(server);
      }
      return false;
    }
    size_t want = remaining < sizeof(scratch) ? remaining : sizeof(scratch);
    ssize_t n = read(server->inpipefd[0], scratch, want);
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
        continue;
      }
      markServerDead(server);
      return false;
    }
    if (n == 0) {
      markServerDead(server);
      return false;
    }
    remaining -= (size_t)n;
  }
  return true;
}

char* LSP_readPacket(LSP_Server* server) {
  // LSP-02: all phases below share one absolute deadline; without it a server
  // trickling bytes resets every per-read poll timeout and freezes the caller
  // (the main/UI thread) inside this function indefinitely.
  const long long deadline_ms = lspMonotonicMs() + LSP_PACKET_READ_DEADLINE_MS;
  char line[LSP_HEADER_LINE_MAX];
  bool first_line = true;
  bool have_content_length = false;
  bool content_length_invalid = false;
  size_t content_length = 0;

  // Header section: buffer lines until the empty CRLF terminator. Header
  // order and extra headers (Content-Type, ...) are tolerated, and the whole
  // section is always consumed up to the terminator, so a malformed section
  // never desynchronizes the stream: the next packet starts right after it.
  bool header_section_ended = false;
  while (!header_section_ended) {
    int n = readServerLine(server, line, sizeof(line), deadline_ms);
    if (n == -2 || n == -4) {
      return NULL; // server marked dead (fatal error or deadline exceeded)
    }
    if (n == -1) {
      return NULL; // poll timeout: give up on this packet
    }
    if (n == -3) {
      first_line = false;
      continue; // oversized garbage line: consumed, ignored
    }

    if (first_line) {
      first_line = false;
      // Tolerate a leading UTF-8 BOM at the start of the header section.
      if (n >= 3 && (unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB &&
          (unsigned char)line[2] == 0xBF) {
        memmove(line, line + 3, strlen(line + 3) + 1);
      }
    }

    // Empty line: end of the header section.
    if (line[0] == '\0' || (line[0] == '\r' && line[1] == '\0')) {
      header_section_ended = true;
      continue;
    }

    // "Name: value" line. Lines without a colon are not headers: ignore them
    // and keep scanning (a desynchronized stream may contain junk lines).
    char* colon = strchr(line, ':');
    if (colon == NULL) {
      continue;
    }
    if (!isContentLengthHeaderName(line, (size_t)(colon - line))) {
      continue; // other headers (Content-Type, ...) are ignored
    }
    if (have_content_length || content_length_invalid) {
      continue; // first Content-Length wins; duplicates are ignored
    }

    // Extract and validate the Content-Length value.
    const char* value = colon + 1;
    while (*value == ' ' || *value == '\t') {
      value++;
    }
    errno = 0;
    char* endptr = NULL;
    unsigned long parsed_len = strtoul(value, &endptr, 10);
    if (value[0] < '0' || value[0] > '9' || errno == ERANGE || endptr == value ||
        (*endptr != '\0' && *endptr != ' ' && *endptr != '\t' && *endptr != '\r' && *endptr != '\n')) {
      fprintf(stderr, "Error with lsp read : couldn't extract content length from '%s'.\r\n", line);
      content_length_invalid = true;
      continue;
    }
    have_content_length = true;
    content_length = (size_t)parsed_len;
  }

  if (!have_content_length) {
    fprintf(stderr, "Error with lsp read : no usable 'Content-Length' header in the packet header section.\r\n");
    return NULL;
  }

  // Rejected length (0 or > 64 MiB): drain exactly content_length body bytes
  // when the size is known, so the stream stays aligned with the next packet.
  if (content_length == 0 || content_length > LSP_MAX_PACKET_SIZE) {
    if (content_length > 0 && !drainServerBody(server, content_length, deadline_ms)) {
      return NULL;
    }
    fprintf(stderr, "Error with lsp read : rejected Content-Length '%zu' (must be in 1..%d).\r\n", content_length,
            LSP_MAX_PACKET_SIZE);
    return NULL;
  }

  // reach first '{' some lsp servers add more break lines...  :/
  bool found_brace = false;
  while (!found_brace) {
    int ms_left = lspDeadlineRemainingMs(deadline_ms);
    if (ms_left == 0) {
      fprintf(stderr, "LSP packet read deadline exceeded while scanning for the body.\n");
      markServerDead(server);
      return NULL;
    }
    struct pollfd pfd = {.fd = server->inpipefd[0], .events = POLLIN};
    int pr = poll(&pfd, 1, ms_left < LSP_HEADER_POLL_TIMEOUT_MS ? ms_left : LSP_HEADER_POLL_TIMEOUT_MS);
    if (pr < 0) {
      if (errno == EINTR) {
        continue;
      }
      return NULL;
    }
    if (pr == 0) {
      if (lspDeadlineRemainingMs(deadline_ms) == 0) {
        fprintf(stderr, "LSP packet read deadline exceeded while scanning for the body.\n");
        markServerDead(server);
      }
      return NULL;
    }
    char c;
    ssize_t n = read(server->inpipefd[0], &c, 1);
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
        continue;
      }
      markServerDead(server);
      return NULL;
    }
    if (n == 0) {
      markServerDead(server);
      return NULL;
    }
    found_brace = (c == '{');
  }

  // Allocate the content array
  char* content = malloc(content_length + 1 /* +1 for null char*/);
  if (content == NULL) {
    return NULL;
  }

  content[0] = '{'; // We already read the first '{'
  size_t bytes_read = 0;
  while (bytes_read < content_length - 1) {
    // LSP-02: the 2 s body timeout below is per read; without this cumulative
    // check a server trickling one byte inside every 2 s window would keep
    // the UI thread inside this loop for hours.
    int ms_left = lspDeadlineRemainingMs(deadline_ms);
    if (ms_left == 0) {
      fprintf(stderr, "LSP packet read deadline exceeded while reading the body.\n");
      markServerDead(server);
      free(content);
      return NULL;
    }
    struct pollfd pfd = {.fd = server->inpipefd[0], .events = POLLIN};
    int pr = poll(&pfd, 1, ms_left < LSP_BODY_POLL_TIMEOUT_MS ? ms_left : LSP_BODY_POLL_TIMEOUT_MS);
    if (pr < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (pr == 0) {
      fprintf(stderr, "LSP timeout while reading body.\n");
      if (lspDeadlineRemainingMs(deadline_ms) == 0) {
        fprintf(stderr, "LSP packet read deadline exceeded while reading the body.\n");
        markServerDead(server);
      }
      break;
    }
    ssize_t r = read(server->inpipefd[0], content + 1 + bytes_read, content_length - 1 - bytes_read);
    if (r < 0) {
      if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
        continue;
      }
      markServerDead(server);
      break;
    }
    if (r == 0) {
      markServerDead(server);
      break;
    }
    bytes_read += (size_t)r;
  }
  if (bytes_read < content_length - 1) {
    free(content);
    return NULL;
  }
  content[bytes_read + 1] = '\0';

  return content;
}

cJSON* LSP_readPacketAsJSON(LSP_Server* server, bool block) {
  // LSP-06: window/logMessage packets are drained iteratively. The previous
  // self-call kept one stack frame per queued log message, so a chatty (or
  // malicious) server could overflow the stack with a long burst.
  while (true) {
    if (block == false) {
      struct pollfd pfd = {.fd = server->inpipefd[0], .events = POLLIN};
      int pr = poll(&pfd, 1, 0);
      if (pr != 1) {
        return NULL;
      }
      if ((pfd.revents & (POLLERR | POLLNVAL)) || ((pfd.revents & POLLHUP) && !(pfd.revents & POLLIN))) {
        markServerDead(server);
        return NULL;
      }
    }
    char* content_str = LSP_readPacket(server);
    if (content_str == NULL) {
      return NULL;
    }
    cJSON* at_return = cJSON_Parse(content_str);
    if (at_return == NULL) {
      free(content_str);
      return NULL;
    }
    if (LSP_getPacketType(at_return) != LSP_RESPONSE) {
      if (strcmp("window/logMessage", LSP_getPacketMethod(at_return)) == 0) {
        cJSON* message_obj = cJSON_GetObjectItem(LSP_getNotificationParams(at_return), "message");
        fprintf(stderr, "Server log : %s\n", cJSON_GetStringValue(message_obj));
        cJSON_Delete(at_return);
        free(content_str);
        continue;
      }
    }
    free(content_str);
    return at_return;
  }
}

static int _LSP_sendPacketInternal(LSP_Server* server, char* method, char* params, LSP_PACKET_TYPE type,
                                   LSP_PacketID id) {
  char* content_str;
  cJSON* json_request_obj = NULL;

  if (type == LSP_RESPONSE) {
    // For responses, params already contains the full JSON string
    content_str = strdup(params);
  }
  else {
    if (params == NULL) {
      params = "{}";
    }
    json_request_obj = cJSON_CreateObject();
    cJSON_AddStringToObject(json_request_obj, "jsonrpc", "2.0");
    if (method) {
      cJSON_AddStringToObject(json_request_obj, "method", method);
    }
    cJSON_AddRawToObject(json_request_obj, "params", params);
    if (type == LSP_REQUEST) {
      cJSON_AddNumberToObject(json_request_obj, "id", id);
    }
    content_str = cJSON_PrintUnformatted(json_request_obj);
  }

  size_t content_length = strlen(content_str);
  size_t buf_size = content_length + 64;
  char* atSend = malloc(buf_size);
  if (atSend == NULL) {
    free(content_str);
    if (json_request_obj) {
      cJSON_Delete(json_request_obj);
    }
    return -1;
  }

  int total_len = snprintf(atSend, buf_size, "Content-Length: %zu\r\n\r\n%s", content_length, content_str);
  if (total_len < 0 || (size_t)total_len >= buf_size) {
    free(atSend);
    free(content_str);
    if (json_request_obj) {
      cJSON_Delete(json_request_obj);
    }
    return -1;
  }

  size_t written = 0;
  while (written < (size_t)total_len) {
    ssize_t w = write(server->outpipefd[1], atSend + written, (size_t)total_len - written);
    if (w < 0) {
      if (errno == EINTR) {
        continue;
      }
      free(atSend);
      free(content_str);
      if (json_request_obj) {
        cJSON_Delete(json_request_obj);
      }
      return -1;
    }
    written += (size_t)w;
  }
  free(atSend);

  // Logging
  if (type == LSP_RESPONSE) {
    fprintf(stderr, "\n\n ================ RESPONSE ================>>> \n");
  }
  else {
    fprintf(stderr, "\n\n ================ %s ================>>> \n", method ? method : "NOTIFICATION");
  }

  if (params) {
    cJSON* params_2 = cJSON_Parse(params);
    if (params_2) {
      char* text = cJSON_Print(params_2);
      fprintf(stderr, "%s\n", text);
      free(text);
      cJSON_Delete(params_2);
    }
    else {
      fprintf(stderr, "%s\n", params);
    }
  }

  free(content_str);
  if (json_request_obj) {
    cJSON_Delete(json_request_obj);
  }

  if (type == LSP_REQUEST) {
    return id;
  }
  return 0;
}

// LSP-07: internal send core. `coalesce_key` (NULL for every caller except
// LSP_notifyLspFileDidChange) marks a packet as coalescable while it waits in
// the pending queue: see the queueing branch below.
static int lsp_sendPacketEx(LSP_Server* server, char* method, char* params, LSP_PACKET_TYPE type,
                            const char* coalesce_key) {
  if (server == NULL || !server->lock_initialized) {
    return 0;
  }
  bool is_initialize = (method != NULL && strcmp(method, "initialize") == 0);

  pthread_mutex_lock(&server->pending_lock);
  if (server->is_closing || server->is_dead) {
    pthread_mutex_unlock(&server->pending_lock);
    return 0;
  }

  LSP_PacketID packet_id = 0;
  if (type == LSP_REQUEST) {
    server->request_id++;
    packet_id = server->request_id;
  }

  // Buffer packets until the initialize handshake and pending queue flush complete.
  if (!is_initialize && !server->is_init_done) {
    // LSP-07: coalesce per-key (per-URI) notifications. A newer change for a
    // document that already has one pending supersedes the older queued entry
    // IN PLACE (order relative to an earlier didOpen for the same URI is
    // preserved): only the latest full-text snapshot can matter to the server,
    // and one entry per URI is what bounds the queue during a slow init.
    if (coalesce_key != NULL && method != NULL) {
      for (LSP_PendingPacket* curr = server->pending_packets; curr != NULL; curr = curr->next) {
        if (curr->coalesce_key != NULL && curr->method != NULL && strcmp(curr->method, method) == 0 &&
            strcmp(curr->coalesce_key, coalesce_key) == 0) {
          char* new_params = strdup(params ? params : "{}");
          if (new_params != NULL) {
            free(curr->params);
            curr->params = new_params;
          }
          // On OOM the stale entry stays queued: it is still a valid (older)
          // notification for the same document.
          pthread_mutex_unlock(&server->pending_lock);
          return (int)packet_id;
        }
      }
    }

    // LSP-07: cap the queue. Overflow policy: REFUSE-NEW (drop the incoming
    // packet, keep the queued ones). FIFO order is preserved — a dropped
    // didChange can never slip ahead of a still-queued didOpen it depends on —
    // and a refused request returns id 0, so its caller registers no response
    // context for a packet that was never sent. The drop is logged with an
    // "LSP-07" marker so it is greppable.
    int pending_count = 0;
    for (LSP_PendingPacket* curr = server->pending_packets; curr != NULL; curr = curr->next) {
      pending_count++;
    }
    if (pending_count >= LSP_MAX_PENDING_PACKETS) {
      fprintf(stderr, "LSP-07: pending packet queue full (%d packets); dropping new packet method=%s uri=%s\n",
              pending_count, method ? method : "(none)", coalesce_key ? coalesce_key : "(none)");
      pthread_mutex_unlock(&server->pending_lock);
      return 0;
    }

    LSP_PendingPacket* new_packet = malloc(sizeof(LSP_PendingPacket));
    if (new_packet == NULL) {
      // LSP-07: the old code never checked this malloc (NULL-deref on OOM).
      pthread_mutex_unlock(&server->pending_lock);
      return 0;
    }
    new_packet->method = method ? strdup(method) : NULL;
    new_packet->params = strdup(params ? params : "{}");
    new_packet->type = type;
    new_packet->id = packet_id;
    new_packet->coalesce_key = coalesce_key != NULL ? strdup(coalesce_key) : NULL;
    new_packet->next = NULL;

    if ((method != NULL && new_packet->method == NULL) || new_packet->params == NULL ||
        (coalesce_key != NULL && new_packet->coalesce_key == NULL)) {
      // LSP-07: allocation checks — drop the packet instead of queueing a
      // half-initialized node.
      free(new_packet->method);
      free(new_packet->params);
      free(new_packet->coalesce_key);
      free(new_packet);
      pthread_mutex_unlock(&server->pending_lock);
      return 0;
    }

    if (server->pending_packets == NULL) {
      server->pending_packets = new_packet;
    }
    else {
      LSP_PendingPacket* curr = server->pending_packets;
      while (curr->next != NULL) {
        curr = curr->next;
      }
      curr->next = new_packet;
    }
    pthread_mutex_unlock(&server->pending_lock);
    return (int)packet_id;
  }
  pthread_mutex_unlock(&server->pending_lock);

  int res = _LSP_sendPacketInternal(server, method, params, type, packet_id);
  if (res < 0) {
    pthread_mutex_lock(&server->pending_lock);
    server->is_dead = true;
    server->is_init_done = false;
    freePendingPackets(server);
    pthread_mutex_unlock(&server->pending_lock);
    return 0;
  }
  return res;
}

int LSP_sendPacket(LSP_Server* server, char* method, char* params, LSP_PACKET_TYPE type) {
  return lsp_sendPacketEx(server, method, params, type, NULL);
}

int LSP_sendPacketWithJSON(LSP_Server* server, char* method, cJSON* content, LSP_PACKET_TYPE type) {
  char* json_params = cJSON_PrintUnformatted(content);
  int temp_id = LSP_sendPacket(server, method, json_params, type);
  free(json_params);
  return temp_id;
}

// LSP-07: JSON-params send with an explicit pending-queue coalescing key
// (only meaningful while the packet gets queued before is_init_done).
static int lsp_sendPacketWithJSONKey(LSP_Server* server, char* method, cJSON* content, LSP_PACKET_TYPE type,
                                     const char* coalesce_key) {
  char* json_params = cJSON_PrintUnformatted(content);
  int temp_id = lsp_sendPacketEx(server, method, json_params, type, coalesce_key);
  free(json_params);
  return temp_id;
}

//////// ---------------- JSON-RPC ID MATCHING (LSP-16) ----------------

/* LSP-16: JSON-RPC request ids are numbers OR strings (both spec-legal).
 * Alwide only ever SENDS numeric ids, but:
 *   - a server MAY answer a request with the id echoed as a string,
 *   - a server MAY originate requests (window/workDoneProgress/create, ...)
 *     with string ids of its own.
 * The internal model keeps numeric ids (LSP_PacketID), so matching and
 * echoing go through the id's cJSON item, never through a blind numeric
 * conversion: cJSON_GetNumberValue() returns NaN for non-numbers and
 * (unsigned long)NaN is undefined behavior (0x8000000000000000 on x86-64).
 * Pre-fix that garbage never matched a string id: the init loop spun on a
 * string-echoed initialize answer until the read deadline marked the server
 * dead, and string-echoed feature responses fell to the orphan-drop path.
 *
 * Mechanism — canonical decimal-string comparison on both sides: a numeric
 * id item renders as its unsigned integer value, a string id item renders
 * as-is, and a pending context's numeric id renders the same way. So
 * numeric 5 matches internal id 5, string "5" matches internal id 5 (the
 * spec-legal echo case), string "abc" matches no numeric internal id (it
 * falls to the orphan-drop path), and ids with no canonical form (null /
 * bool / object / array, negative or out-of-range numbers, strings too long
 * to hold — a truncated comparison must never match) never match anything.
 * Server-originated requests are answered by echoing their id ITEM verbatim
 * (type preserved), so the server can match its own request. */
#define LSP_CANONICAL_ID_BUF 32

static bool lspCanonicalIdString(cJSON* id_item, char* buf, size_t bufsize) {
  if (id_item == NULL) {
    return false;
  }
  if (cJSON_IsNumber(id_item)) {
    double value = id_item->valuedouble;
    // NaN / negative / out of unsigned-long range: no canonical form.
    if (!(value >= 0.0) || value >= 18446744073709551616.0 || value > (double)ULONG_MAX) {
      return false;
    }
    snprintf(buf, bufsize, "%lu", (unsigned long)value);
    return true;
  }
  if (cJSON_IsString(id_item)) {
    if (strlen(id_item->valuestring) >= bufsize) {
      return false; // cannot hold it: refuse instead of comparing a truncation
    }
    snprintf(buf, bufsize, "%s", id_item->valuestring);
    return true;
  }
  return false;
}

// LSP-16: true iff the packet's "id" item canonically equals `expected` — a
// numeric id Alwide sent. Covers the string-echo case (server answers id N
// as "N").
static bool lspPacketIdMatches(cJSON* packet, LSP_PacketID expected) {
  char wire_id[LSP_CANONICAL_ID_BUF];
  if (!lspCanonicalIdString(cJSON_GetObjectItem(packet, "id"), wire_id, sizeof(wire_id))) {
    return false;
  }
  char expected_id[LSP_CANONICAL_ID_BUF];
  snprintf(expected_id, sizeof(expected_id), "%lu", (unsigned long)expected);
  return strcmp(wire_id, expected_id) == 0;
}

LSP_PACKET_TYPE LSP_getPacketType(cJSON* content) {
  cJSON* id_obj = cJSON_GetObjectItem(content, "id");
  cJSON* method_obj = cJSON_GetObjectItem(content, "method");
  if (id_obj != NULL && method_obj == NULL) {
    return LSP_RESPONSE;
  }
  if (method_obj != NULL && id_obj == NULL) {
    return LSP_NOTIFICATION;
  }
  if (method_obj != NULL && id_obj != NULL) {
    return LSP_REQUEST;
  }

  // If there something wrong with server happened. Or something not handled.
  assert(false);
  return LSP_RESPONSE;
}


void LSP_addResponseContext(LSP_Server* server, LSP_PacketID id, char* method, char* file_name, void* payload) {
  if (id == 0) {
    free(payload);
    return;
  }
  LSP_ResponseContext* new_context = malloc(sizeof(LSP_ResponseContext));
  new_context->next = NULL;
  new_context->id = id;
  new_context->method = method;
  snprintf(new_context->file_name, PATH_MAX, "%s", file_name);
  new_context->payload = payload;

  // LSP-08: pending_lock serializes list mutations against markServerDead,
  // which now clears the whole list (possibly from the init thread).
  if (server->lock_initialized) {
    pthread_mutex_lock(&server->pending_lock);
  }
  new_context->next = server->response_contexts;
  server->response_contexts = new_context;
  if (server->lock_initialized) {
    pthread_mutex_unlock(&server->pending_lock);
  }
}


// LSP-16: pop by the response's id ITEM (canonical comparison — see
// lspCanonicalIdString): a numeric id matches a numeric context, a
// string-echoed id matches the numeric id it echoes, anything else (or no
// match) → false → the caller's orphan-drop path. Ownership contract
// unchanged: the popped node's payload pointer is copied into *context and
// only the list node is freed here (the caller/dispatcher consumes or frees
// the payload — LSP-15).
bool LSP_popResponseContext(LSP_Server* server, cJSON* id_item, LSP_ResponseContext* context) {
  char wire_id[LSP_CANONICAL_ID_BUF];
  if (!lspCanonicalIdString(id_item, wire_id, sizeof(wire_id))) {
    return false; // null/bool/object/array id, unusable number, over-long string
  }

  // LSP-08: see LSP_addResponseContext (list may be cleared by markServerDead).
  if (server->lock_initialized) {
    pthread_mutex_lock(&server->pending_lock);
  }
  bool found = false;
  LSP_ResponseContext** link = &server->response_contexts;
  while (*link != NULL) {
    char context_id[LSP_CANONICAL_ID_BUF];
    snprintf(context_id, sizeof(context_id), "%lu", (unsigned long)(*link)->id);
    if (strcmp(context_id, wire_id) == 0) {
      *context = **link;
      LSP_ResponseContext* tmp = *link;
      *link = tmp->next;
      free(tmp);
      found = true;
      break;
    }
    link = &(*link)->next;
  }
  if (server->lock_initialized) {
    pthread_mutex_unlock(&server->pending_lock);
  }
  return found;
}

bool LSP_hasPendingRequest(LSP_Server* server, char* method) {
  if (!LSP_isServerReady(server)) {
    return false;
  }
  // LSP-08: lock for the list walk (isServerReady above already took and
  // released the lock — do not nest).
  if (server->lock_initialized) {
    pthread_mutex_lock(&server->pending_lock);
  }
  bool pending = false;
  LSP_ResponseContext* current = server->response_contexts;
  while (current != NULL) {
    if (strcmp(current->method, method) == 0) {
      pending = true;
      break;
    }
    current = current->next;
  }
  if (server->lock_initialized) {
    pthread_mutex_unlock(&server->pending_lock);
  }
  return pending;
}

// LSP-04: file-aware variant of LSP_hasPendingRequest (no isServerReady gate:
// de-duplication must stay conservative even while a server is transitioning).
bool LSP_hasPendingRequestForFile(LSP_Server* server, const char* method, const char* file_name) {
  if (server == NULL || method == NULL || file_name == NULL) {
    return false;
  }
  // LSP-08: lock for the list walk (see LSP_addResponseContext).
  if (server->lock_initialized) {
    pthread_mutex_lock(&server->pending_lock);
  }
  bool pending = false;
  LSP_ResponseContext* current = server->response_contexts;
  while (current != NULL) {
    if (strcmp(current->method, method) == 0 && strcmp(current->file_name, file_name) == 0) {
      pending = true;
      break;
    }
    current = current->next;
  }
  if (server->lock_initialized) {
    pthread_mutex_unlock(&server->pending_lock);
  }
  return pending;
}

// LSP-04: unregister matching pending contexts so a late server response for
// them is dropped as an orphan (LSP-01) instead of being applied to a buffer
// that changed since the request was sent. Frees each context's payload too
// (NULL for formatting contexts; free(NULL) is safe).
int LSP_dropResponseContexts(LSP_Server* server, const char* method, const char* file_name) {
  if (server == NULL || method == NULL) {
    return 0;
  }
  // LSP-08: lock for the list mutations (see LSP_addResponseContext).
  if (server->lock_initialized) {
    pthread_mutex_lock(&server->pending_lock);
  }
  int dropped = 0;
  LSP_ResponseContext** link = &server->response_contexts;
  while (*link != NULL) {
    LSP_ResponseContext* current = *link;
    bool matches = strcmp(current->method, method) == 0 &&
                   (file_name == NULL || strcmp(current->file_name, file_name) == 0);
    if (matches) {
      *link = current->next;
      free(current->payload);
      free(current);
      dropped++;
    }
    else {
      link = &current->next;
    }
  }
  if (server->lock_initialized) {
    pthread_mutex_unlock(&server->pending_lock);
  }
  return dropped;
}

// LSP-08: caller contract — either hold pending_lock (markServerDead does, the
// lock may otherwise be taken concurrently by the init thread) or be in a
// single-threaded context (LSP_closeLSPServer calls this only after joining
// the init thread). The function itself must NOT take the lock (non-recursive
// mutex; markServerDead calls it while holding it).
void LSP_clearResponseContext(LSP_Server* server) {
  LSP_ResponseContext* current = server->response_contexts;
  while (current != NULL) {
    LSP_ResponseContext* tmp = current;
    current = current->next;
    free(tmp->payload);
    free(tmp);
  }
  server->response_contexts = NULL;
}


//////// ----------------- Created Functions ---------------


//// -------- Tools Functions --------

// TODO add capacity when implemented to the init packet
static cJSON* buildInitPacket(LSP_Server* lsp, char* client_name, char* client_version, char* current_workspace_path) {
  cJSON* init_params = cJSON_CreateObject();
  cJSON_AddNumberToObject(init_params, "processId", lsp->pid);

  char workspaceURI[URI_MAX];
  getLocalURI(current_workspace_path, workspaceURI);

  cJSON_AddStringToObject(init_params, "rootUri", workspaceURI);
  cJSON_AddStringToObject(init_params, "rootPath", current_workspace_path);

  cJSON* client_info = cJSON_AddObjectToObject(init_params, "clientInfo");
  cJSON_AddStringToObject(client_info, "name", client_name);
  cJSON_AddStringToObject(client_info, "version", client_version);

  cJSON* capabilities = cJSON_AddObjectToObject(init_params, "capabilities");

  cJSON* general = cJSON_AddObjectToObject(capabilities, "general");
  cJSON* positionEncodings = cJSON_AddArrayToObject(general, "positionEncodings");
  cJSON_AddItemToArray(positionEncodings, cJSON_CreateString("utf-32"));
  cJSON_AddItemToArray(positionEncodings, cJSON_CreateString("utf-8"));
  cJSON_AddItemToArray(positionEncodings, cJSON_CreateString("utf-16"));

  cJSON* textDocument = cJSON_AddObjectToObject(capabilities, "textDocument");

  // Synchronization
  cJSON* sync = cJSON_AddObjectToObject(textDocument, "synchronization");
  cJSON_AddBoolToObject(sync, "dynamicRegistration", true);
  cJSON_AddBoolToObject(sync, "willSave", true);
  cJSON_AddBoolToObject(sync, "didSave", true);

  // Completion
  cJSON* completion = cJSON_AddObjectToObject(textDocument, "completion");
  cJSON_AddBoolToObject(completion, "dynamicRegistration", true);
  cJSON* completionItem = cJSON_AddObjectToObject(completion, "completionItem");
  cJSON_AddBoolToObject(completionItem, "snippetSupport", false);

  // Formatting
  cJSON* formatting = cJSON_AddObjectToObject(textDocument, "formatting");
  cJSON_AddBoolToObject(formatting, "dynamicRegistration", true);

  // On-Type Formatting
  cJSON* onType = cJSON_AddObjectToObject(textDocument, "onTypeFormatting");
  cJSON_AddBoolToObject(onType, "dynamicRegistration", true);

  cJSON* signatureHelp = cJSON_AddObjectToObject(textDocument, "signatureHelp");
  cJSON_AddBoolToObject(signatureHelp, "dynamicRegistration", true);
  cJSON* signatureInformation = cJSON_AddObjectToObject(signatureHelp, "signatureInformation");
  cJSON* parameterInformation = cJSON_AddObjectToObject(signatureInformation, "parameterInformation");
  cJSON_AddBoolToObject(parameterInformation, "labelOffsetSupport", true);

  cJSON* codeAction = cJSON_AddObjectToObject(textDocument, "codeAction");
  cJSON_AddBoolToObject(codeAction, "dynamicRegistration", true);
  cJSON* codeActionLiteralSupport = cJSON_AddObjectToObject(codeAction, "codeActionLiteralSupport");
  cJSON* codeActionKind = cJSON_AddObjectToObject(codeActionLiteralSupport, "codeActionKind");
  cJSON* valueSet = cJSON_AddArrayToObject(codeActionKind, "valueSet");
  cJSON_AddItemToArray(valueSet, cJSON_CreateString("quickfix"));
  cJSON_AddItemToArray(valueSet, cJSON_CreateString("refactor"));
  cJSON_AddBoolToObject(codeAction, "isPreferredSupport", true);


  cJSON* workspace_cap = cJSON_AddObjectToObject(capabilities, "workspace");
  cJSON_AddBoolToObject(workspace_cap, "applyEdit", true);
  cJSON* executeCommand = cJSON_AddObjectToObject(workspace_cap, "executeCommand");
  cJSON_AddBoolToObject(executeCommand, "dynamicRegistration", true);

  cJSON* workspace_array = cJSON_AddArrayToObject(init_params, "workspaceFolders");

  cJSON* workspace = cJSON_CreateObject();
  cJSON_AddStringToObject(workspace, "uri", workspaceURI);
  cJSON_AddStringToObject(workspace, "name", basename(current_workspace_path));
  cJSON_AddItemToArray(workspace_array, workspace);

  return init_params;
}

static void extractDataFromServerCapability(LSP_Server* lsp) {
  cJSON* server_capabilities = cJSON_GetObjectItem(lsp->init_result, "capabilities");

  // Default to UTF-16
  LSP_PositionEncoding encoding = LSP_POSITION_ENCODING_UTF16;
  // Default to Full (1) or None (0)? LSP spec says servers should provide it.
  // If not provided, we'll assume None to be safe, or Full if we want to try.
  int sync_kind = 0;
  char** trigger_chars = NULL;
  int trigger_chars_count = 0;

  if (server_capabilities) {
    cJSON* sync = cJSON_GetObjectItem(server_capabilities, "textDocumentSync");
    if (sync) {
      if (cJSON_IsNumber(sync)) {
        sync_kind = sync->valueint;
      }
      else if (cJSON_IsObject(sync)) {
        cJSON* change = cJSON_GetObjectItem(sync, "change");
        if (change && cJSON_IsNumber(change)) {
          sync_kind = change->valueint;
        }
      }
    }

    cJSON* positionEncoding = cJSON_GetObjectItem(server_capabilities, "positionEncoding");
    if (positionEncoding && cJSON_IsString(positionEncoding)) {
      char* encoding_str = cJSON_GetStringValue(positionEncoding);
      if (strcmp(encoding_str, "utf-32") == 0) {
        encoding = LSP_POSITION_ENCODING_UTF32;
      }
      else if (strcmp(encoding_str, "utf-8") == 0) {
        encoding = LSP_POSITION_ENCODING_UTF8;
      }
    }

    cJSON* onType = cJSON_GetObjectItem(server_capabilities, "documentOnTypeFormattingProvider");
    if (onType) {
      cJSON* first = cJSON_GetObjectItem(onType, "firstTriggerCharacter");
      cJSON* more = cJSON_GetObjectItem(onType, "moreTriggerCharacter");
      int count = (first ? 1 : 0) + (more ? cJSON_GetArraySize(more) : 0);
      if (count > 0) {
        trigger_chars = malloc(sizeof(char*) * count);
        if (first && cJSON_IsString(first)) {
          trigger_chars[trigger_chars_count++] = strdup(first->valuestring);
        }
        if (more && cJSON_IsArray(more)) {
          cJSON* item;
          cJSON_ArrayForEach(item, more) {
            if (cJSON_IsString(item)) {
              trigger_chars[trigger_chars_count++] = strdup(item->valuestring);
            }
          }
        }
      }
    }
  }

  pthread_mutex_lock(&lsp->pending_lock);
  lsp->position_encoding = encoding;
  lsp->sync_kind = sync_kind;
  lsp->on_type_trigger_chars = trigger_chars;
  lsp->on_type_trigger_chars_count = trigger_chars_count;
  pthread_mutex_unlock(&lsp->pending_lock);
}

// TODO Implement send of Capabality
// https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/#initialize
void LSP_initializeServer(LSP_Server* lsp, char* client_name, char* client_version, char* current_workspace_path) {
  pthread_mutex_lock(&lsp->pending_lock);
  bool closing = lsp->is_closing;
  pthread_mutex_unlock(&lsp->pending_lock);
  if (closing) {
    return;
  }

  cJSON* init_params = buildInitPacket(lsp, client_name, client_version, current_workspace_path);
  int tmp_id = LSP_sendPacketWithJSON(lsp, "initialize", init_params, LSP_REQUEST);

  // print for logs. to delete.
  char* init_params_text = cJSON_Print(init_params);
  if (init_params_text != NULL) {
    fprintf(stderr, "INIT_SEND:\n%s\n", init_params_text);
    free(init_params_text);
  }

  cJSON_Delete(init_params);

  if (tmp_id == 0) {
    // LSP-08: route through markServerDead so a failed handshake gets the full
    // death handling (response-context cleanup + child reap) as well.
    markServerDead(lsp);
    return;
  }

  // Wait for the lsp init packet to be received
  cJSON* content = NULL;
  while (true) {
    content = LSP_readPacketAsJSON(lsp, true);
    if (content == NULL) {
      fprintf(stderr, "LSP server closed connection during initialization.\n");
      // LSP-08: full death handling (response contexts + child reap), same as
      // every other death-detection path.
      markServerDead(lsp);
      return;
    }
    LSP_PACKET_TYPE type = LSP_getPacketType(content);
    // LSP-16: canonical id match — a server answering `initialize` with the
    // id echoed as a STRING (spec-legal) matches the numeric id we sent;
    // pre-fix the blind numeric conversion never matched it and the loop
    // spun until the read deadline marked the server dead.
    if (type == LSP_RESPONSE && lspPacketIdMatches(content, (LSP_PacketID)tmp_id)) {
      break;
    }
    // LSP-19: proper per-method answers for server-originated requests —
    // upgrades LSP-06's blanket result:null stop-gap: null acks for
    // window/showMessageRequest and client/(un)registerCapability, -32601
    // MethodNotFound for everything else (id echoed verbatim, LSP-16).
    // Still sent DIRECTLY via _LSP_sendPacketInternal: LSP_sendPacket()
    // would queue the answer until is_init_done — precisely the stall LSP-06
    // removed and a chatty server could die waiting on.
    if (type == LSP_REQUEST) {
      cJSON* answer = LSP_buildServerRequestAnswer(content);
      if (answer != NULL) {
        char* response_text = cJSON_PrintUnformatted(answer);
        if (response_text != NULL) {
          _LSP_sendPacketInternal(lsp, NULL, response_text, LSP_RESPONSE, 0);
          free(response_text);
        }
        cJSON_Delete(answer);
      }
    }
    // Notifications and any already-answered request are consumed here.
    cJSON_Delete(content);
  }

  if (cJSON_GetObjectItem(content, "error") != NULL || cJSON_GetObjectItem(content, "result") == NULL) {
    fprintf(stderr, "LSP server rejected initialize request.\n");
    cJSON_Delete(content);
    markServerDead(lsp);
    return;
  }

  lsp->init_result = LSP_extractPacketResult(content);

  // Extract data from the packet just received from the lsp server.
  extractDataFromServerCapability(lsp);

  // print for logs. to delete.
  char* init_text = cJSON_Print(lsp->init_result);
  if (init_text != NULL) {
    fprintf(stderr, "INIT: \n%s\n", init_text);
    free(init_text);
  }

  cJSON_Delete(content);

  pthread_mutex_lock(&lsp->pending_lock);
  if (lsp->is_closing) {
    freePendingPackets(lsp);
    pthread_mutex_unlock(&lsp->pending_lock);
    return;
  }
  pthread_mutex_unlock(&lsp->pending_lock);

  // Mandatory 'initialized' notification after initialization handshake (written outside pending_lock).
  bool ok = (_LSP_sendPacketInternal(lsp, "initialized", "{}", LSP_NOTIFICATION, 0) >= 0);

  // Drain pending packets in batches outside pending_lock so write() never blocks holding pending_lock.
  while (true) {
    pthread_mutex_lock(&lsp->pending_lock);
    bool closing = lsp->is_closing;
    pthread_mutex_unlock(&lsp->pending_lock);
    if (closing) {
      // Server is being closed on purpose: keep the old quiet cleanup.
      pthread_mutex_lock(&lsp->pending_lock);
      lsp->is_init_done = false;
      freePendingPackets(lsp);
      pthread_mutex_unlock(&lsp->pending_lock);
      break;
    }
    if (!ok) {
      // LSP-08: a write failure during the post-init flush is a server death —
      // full death handling (response contexts + child reap).
      markServerDead(lsp);
      break;
    }

    LSP_PendingPacket* batch = lsp->pending_packets;
    lsp->pending_packets = NULL;
    if (batch == NULL) {
      lsp->is_init_done = true;
      pthread_mutex_unlock(&lsp->pending_lock);
      break;
    }
    pthread_mutex_unlock(&lsp->pending_lock);

    while (batch != NULL) {
      if (ok && _LSP_sendPacketInternal(lsp, batch->method, batch->params, batch->type, batch->id) < 0) {
        ok = false;
      }
      LSP_PendingPacket* tmp = batch;
      batch = batch->next;
      free(tmp->method);
      free(tmp->params);
      free(tmp->coalesce_key); // LSP-07
      free(tmp);
    }
  }
}


cJSON* LSP_extractPacketResult(cJSON* response_obj) {
  cJSON* at_return = cJSON_GetObjectItem(response_obj, "result");
  cJSON_DetachItemFromObject(response_obj, "result");
  return at_return;
}

LSP_PacketID LSP_getPacketID(cJSON* request_body) {
  assert(LSP_getPacketType(request_body) == LSP_REQUEST || LSP_getPacketType(request_body) == LSP_RESPONSE);
  cJSON* id_obj = cJSON_GetObjectItem(request_body, "id");
  assert(id_obj != NULL);
  // LSP-16: never convert a non-numeric id blindly — cJSON_GetNumberValue()
  // returns NaN for non-numbers and (unsigned long)NaN is undefined behavior.
  // Numeric ids convert exactly within the range guards; string (or otherwise
  // unusable) ids have no numeric representation in the internal model and
  // return 0, the LSP-07 "no request was sent" sentinel — no response context
  // ever holds id 0, so such a packet can never match a context. Callers that
  // must handle string ids (response matching, request echoing) pass the
  // cJSON id item instead of using this numeric extraction.
  if (!cJSON_IsNumber(id_obj)) {
    return 0;
  }
  double value = id_obj->valuedouble;
  if (!(value >= 0.0) || value >= 18446744073709551616.0 || value > (double)ULONG_MAX) {
    return 0;
  }
  return (LSP_PacketID)value;
}

char* LSP_getPacketMethod(cJSON* request_body) {
  assert(LSP_getPacketType(request_body) == LSP_REQUEST || LSP_getPacketType(request_body) == LSP_NOTIFICATION);
  cJSON* method_obj = cJSON_GetObjectItem(request_body, "method");
  assert(method_obj != NULL);
  char* method_name = cJSON_GetStringValue(method_obj);
  return method_name;
}

cJSON* LSP_getPacketResult(cJSON* request_body) {
  assert(LSP_getPacketType(request_body) == LSP_REQUEST || LSP_getPacketType(request_body) == LSP_RESPONSE);
  cJSON* result = cJSON_GetObjectItem(request_body, "result");
  assert(result != NULL);
  return result;
}


cJSON* LSP_getNotificationParams(cJSON* notification_body) {
  assert(LSP_getPacketType(notification_body) == LSP_NOTIFICATION);
  cJSON* param_obj = cJSON_GetObjectItem(notification_body, "params");
  return param_obj;
}

LSP_Position LSP_pos(int lsp_row, int lsp_col) { return (LSP_Position){.row = lsp_row, .column = lsp_col}; }

LSP_Position LSP_getPositionFromJSON(cJSON* json) {
  return LSP_pos(cJSON_GetNumberValue(cJSON_GetObjectItem(json, "line")),
                 cJSON_GetNumberValue(cJSON_GetObjectItem(json, "character")));
}

cJSON* LSP_getJSONPosition(LSP_Position pos) {
  cJSON* position = cJSON_CreateObject();
  cJSON_AddNumberToObject(position, "line", pos.row);
  cJSON_AddNumberToObject(position, "character", pos.column);

  return position;
}


LSP_Range LSP_range(LSP_Position p1, LSP_Position p2) { return (LSP_Range){.pos1 = p1, .pos2 = p2}; }

LSP_Range LSP_getRangeFromJSON(cJSON* json) {
  return LSP_range(LSP_getPositionFromJSON(cJSON_GetObjectItem(json, "start")),
                   LSP_getPositionFromJSON(cJSON_GetObjectItem(json, "end")));
}

cJSON* LSP_getJSONRange(LSP_Range range) {
  cJSON* range_json = cJSON_CreateObject();
  cJSON_AddItemToObject(range_json, "start", LSP_getJSONPosition(range.pos1));
  cJSON_AddItemToObject(range_json, "end", LSP_getJSONPosition(range.pos2));

  return range_json;
}

LSP_TextDocumentItem LSP_getTextDocumentItemOf(char* file_name, char* languageId, int version, char* text) {
  LSP_TextDocumentItem text_document_item;
  snprintf(text_document_item.file_name, sizeof(text_document_item.file_name), "%s", file_name);
  snprintf(text_document_item.languageId, sizeof(text_document_item.languageId), "%s", languageId);
  text_document_item.version = version;
  text_document_item.text = strdup(text);

  return text_document_item;
}

cJSON* LSP_getJSONTextDocumentItem(char* file_name, char* languageId, int version, char* text) {
  cJSON* text_document = cJSON_CreateObject();

  char uri[URI_MAX];
  getLocalURI(file_name, uri);
  cJSON_AddStringToObject(text_document, "uri", uri);
  cJSON_AddStringToObject(text_document, "languageId", languageId);
  cJSON_AddNumberToObject(text_document, "version", version);

  cJSON_AddStringToObject(text_document, "text", text);

  return text_document;
}

LSP_TextDocumentItem LSP_getTextDocumentItemFromJSON(cJSON* json) {
  return LSP_getTextDocumentItemOf(cJSON_GetStringValue(cJSON_GetObjectItem(json, "uri")),
                                   cJSON_GetStringValue(cJSON_GetObjectItem(json, "languageId")),
                                   cJSON_GetNumberValue(cJSON_GetObjectItem(json, "version")),
                                   cJSON_GetStringValue(cJSON_GetObjectItem(json, "text")));
}

void LSP_destroyTextDocumentItem(LSP_TextDocumentItem text_document_item) { free(text_document_item.text); }

LSP_TextDocumentIdentifier LSP_getTextDocumentIdentifierOf(char* file_name) {
  LSP_TextDocumentIdentifier text_id;
  snprintf(text_id.file_name, sizeof(text_id.file_name), "%s", file_name);

  return text_id;
}

cJSON* LSP_getJSONTextDocumentIdentifier(char* file_name) {
  cJSON* text_document_id = cJSON_CreateObject();
  char uri[URI_MAX];
  getLocalURI(file_name, uri);
  cJSON_AddStringToObject(text_document_id, "uri", uri);

  return text_document_id;
}

cJSON* LSP_getJSONTextDocumentIdentifierVersionned(char* file_name, int version) {
  cJSON* text_document_id = cJSON_CreateObject();
  char uri[URI_MAX];
  getLocalURI(file_name, uri);
  cJSON_AddStringToObject(text_document_id, "uri", uri);
  cJSON_AddNumberToObject(text_document_id, "version", version);

  return text_document_id;
}

LSP_TextDocumentIdentifier LSP_getTextDocumentIdentifierFromJSON(cJSON* json) {
  char path[PATH_MAX];
  const char* uri = cJSON_GetStringValue(cJSON_GetObjectItem(json, "uri"));
  if (!decodeFileURI(uri, path, PATH_MAX)) {
    path[0] = '\0';
  }
  return LSP_getTextDocumentIdentifierOf(path);
}

void LSP_destroyTextDocumentIdentifier(LSP_TextDocumentIdentifier* text_document_identifier) {}

LSP_TextDocumentPositionParams LSP_getTextDocumentPositionParamsOf(char* file_name, LSP_Position pos) {
  LSP_TextDocumentPositionParams text_document_position_params;
  text_document_position_params.text_id = LSP_getTextDocumentIdentifierOf(file_name);
  text_document_position_params.position = pos;

  return text_document_position_params;
}

cJSON* LSP_getJSONTextDocumentPositionParams(char* file_name, LSP_Position pos) {
  cJSON* text_document_position_params = cJSON_CreateObject();

  cJSON* text_document_id = LSP_getJSONTextDocumentIdentifier(file_name);
  cJSON_AddItemToObject(text_document_position_params, "textDocument", text_document_id);

  cJSON* position = LSP_getJSONPosition(pos);
  cJSON_AddItemToObject(text_document_position_params, "position", position);

  return text_document_position_params;
}

LSP_TextDocumentPositionParams LSP_getTextDocumentPositionParamsFromJSON(cJSON* json) {
  LSP_TextDocumentIdentifier text_id = LSP_getTextDocumentIdentifierFromJSON(cJSON_GetObjectItem(json, "textDocument"));
  LSP_Position position = LSP_getPositionFromJSON(cJSON_GetObjectItem(json, "position"));
  return LSP_getTextDocumentPositionParamsOf(text_id.file_name, position);
}

void LSP_destroyTextDocumentPositionParams(LSP_TextDocumentPositionParams text_document_position_params) {
  LSP_destroyTextDocumentIdentifier(&text_document_position_params.text_id);
}


LSP_TextEdit LSP_getTextEditOf(LSP_Range range, char* new_text) {
  LSP_TextEdit text_edit;
  text_edit.range = range;
  /* LSP-10: strdup(NULL) dereferences the pointer and kills the process. A
     NULL new_text marks the edit as malformed (server payload without a usable
     "newText"); consumers skip such edits instead of applying an unintended
     empty replacement (see applyTextEdit / applyTextEditsArray). */
  text_edit.new_text = new_text ? strdup(new_text) : NULL;
  return text_edit;
}


cJSON* LSP_getJSONTextEdit(LSP_Range range, char* new_text) {
  cJSON* text_edit = cJSON_CreateObject();

  cJSON* range_json = LSP_getJSONRange(range);
  cJSON_AddItemToObject(text_edit, "range", range_json);

  cJSON_AddStringToObject(text_edit, "newText", new_text);

  return text_edit;
}

/*
 * LSP-10: only a TextEdit carrying a string "newText" and a well-formed
 * "range" (numeric start/end positions) can be applied to the document.
 * Malformed payloads — a missing "newText" (the {"range": ...} placeholder
 * shape seen in the wild), a non-string "newText", or a missing/broken range —
 * used to reach strdup(NULL) (SIGSEGV, one packet kills the editor) or a
 * range-less edit degrading to a write at (0, 0). Parse them into a skip
 * marker instead: new_text == NULL with a zeroed range; applyTextEdit /
 * applyTextEditsArray then leave the document untouched for such edits.
 */
static bool lspTextEditRangeIsValid(cJSON* range) {
  if (!cJSON_IsObject(range)) {
    return false;
  }
  cJSON* start = cJSON_GetObjectItem(range, "start");
  cJSON* end = cJSON_GetObjectItem(range, "end");
  if (!start || !end) {
    return false;
  }
  return cJSON_IsNumber(cJSON_GetObjectItem(start, "line")) &&
         cJSON_IsNumber(cJSON_GetObjectItem(start, "character")) &&
         cJSON_IsNumber(cJSON_GetObjectItem(end, "line")) &&
         cJSON_IsNumber(cJSON_GetObjectItem(end, "character"));
}

LSP_TextEdit LSP_getTextEditFromJSON(cJSON* json) {
  cJSON* range_json = cJSON_GetObjectItem(json, "range");
  cJSON* new_text_json = cJSON_GetObjectItem(json, "newText");
  if (!cJSON_IsString(new_text_json) || !lspTextEditRangeIsValid(range_json)) {
    fprintf(stderr, "LSP : Malformed TextEdit from server (missing \"newText\" or \"range\"): skipping it.\n");
    return (LSP_TextEdit){.range = LSP_range(LSP_pos(0, 0), LSP_pos(0, 0)), .new_text = NULL};
  }
  LSP_Range range = LSP_getRangeFromJSON(range_json);
  return LSP_getTextEditOf(range, cJSON_GetStringValue(new_text_json));
}

void LSP_destroyTextEdit(LSP_TextEdit text_edit) { free(text_edit.new_text); }

LSP_TextDocumentEdit LSP_getTextDocumentEditFromJSON(cJSON* json) {
  LSP_TextDocumentEdit text_document_edit;
  cJSON* text_document = cJSON_GetObjectItem(json, "textDocument");
  cJSON* edits = cJSON_GetObjectItem(json, "edits");

  text_document_edit.text_document = LSP_getTextDocumentIdentifierFromJSON(text_document);
  text_document_edit.edits_count = cJSON_GetArraySize(edits);
  text_document_edit.edits = malloc(sizeof(LSP_TextEdit) * text_document_edit.edits_count);

  for (int i = 0; i < text_document_edit.edits_count; i++) {
    text_document_edit.edits[i] = LSP_getTextEditFromJSON(cJSON_GetArrayItem(edits, i));
  }

  return text_document_edit;
}

void LSP_destroyTextDocumentEdit(LSP_TextDocumentEdit* text_document_edit) {
  LSP_destroyTextDocumentIdentifier(&text_document_edit->text_document);
  for (int i = 0; i < text_document_edit->edits_count; i++) {
    LSP_destroyTextEdit(text_document_edit->edits[i]);
  }
  free(text_document_edit->edits);
}

LSP_WorkspaceEdit LSP_getWorkspaceEditFromJSON(cJSON* json) {
  LSP_WorkspaceEdit workspace_edit = {0};
  if (!json || cJSON_IsNull(json)) {
    return workspace_edit;
  }

  // LSP 3.17 uses 'documentChanges' or 'changes'
  cJSON* document_changes = cJSON_GetObjectItem(json, "documentChanges");
  if (cJSON_IsArray(document_changes)) {
    workspace_edit.document_changes_count = cJSON_GetArraySize(document_changes);
    workspace_edit.document_changes = malloc(sizeof(LSP_TextDocumentEdit) * workspace_edit.document_changes_count);
    for (int i = 0; i < workspace_edit.document_changes_count; i++) {
      workspace_edit.document_changes[i] = LSP_getTextDocumentEditFromJSON(cJSON_GetArrayItem(document_changes, i));
    }
  }
  else {
    cJSON* changes = cJSON_GetObjectItem(json, "changes");
    if (cJSON_IsObject(changes)) {
      workspace_edit.document_changes_count = cJSON_GetArraySize(changes);
      workspace_edit.document_changes = malloc(sizeof(LSP_TextDocumentEdit) * workspace_edit.document_changes_count);
      int i = 0;
      cJSON* file_edits = NULL;
      cJSON_ArrayForEach(file_edits, changes) {
        char path[PATH_MAX];
        if (!decodeFileURI(file_edits->string, path, PATH_MAX)) {
          path[0] = '\0';
        }
        workspace_edit.document_changes[i].text_document = LSP_getTextDocumentIdentifierOf(path);
        workspace_edit.document_changes[i].edits_count = cJSON_GetArraySize(file_edits);
        workspace_edit.document_changes[i].edits =
          malloc(sizeof(LSP_TextEdit) * workspace_edit.document_changes[i].edits_count);
        for (int j = 0; j < workspace_edit.document_changes[i].edits_count; j++) {
          workspace_edit.document_changes[i].edits[j] = LSP_getTextEditFromJSON(cJSON_GetArrayItem(file_edits, j));
        }
        i++;
      }
    }
  }
  return workspace_edit;
}

void LSP_destroyWorkspaceEdit(LSP_WorkspaceEdit* workspace_edit) {
  if (!workspace_edit) {
    return;
  }
  for (int i = 0; i < workspace_edit->document_changes_count; i++) {
    LSP_destroyTextDocumentEdit(&workspace_edit->document_changes[i]);
  }
  free(workspace_edit->document_changes);
  workspace_edit->document_changes = NULL;
  workspace_edit->document_changes_count = 0;
}

LSP_CodeAction LSP_getCodeActionFromJSON(cJSON* json) {
  LSP_CodeAction code_action = {0};
  cJSON* title_item = cJSON_GetObjectItem(json, "title");
  cJSON* kind_item = cJSON_GetObjectItem(json, "kind");
  cJSON* isPreferred_item = cJSON_GetObjectItem(json, "isPreferred");
  cJSON* edit_item = cJSON_GetObjectItem(json, "edit");
  cJSON* command_item = cJSON_GetObjectItem(json, "command");

  if (cJSON_IsString(title_item)) {
    snprintf(code_action.title, 200, "%s", title_item->valuestring);
  }
  if (cJSON_IsString(kind_item)) {
    snprintf(code_action.kind, 50, "%s", kind_item->valuestring);
  }
  code_action.isPreferred = cJSON_IsTrue(isPreferred_item);

  if (edit_item && !cJSON_IsNull(edit_item)) {
    code_action.edit = LSP_getWorkspaceEditFromJSON(edit_item);
    code_action.has_edit = true;
  }

  if (command_item && !cJSON_IsNull(command_item)) {
    cJSON* cmd_str = cJSON_GetObjectItem(command_item, "command");
    cJSON* cmd_args = cJSON_GetObjectItem(command_item, "arguments");
    if (cmd_str && cJSON_IsString(cmd_str)) {
      snprintf(code_action.command.command, 100, "%s", cmd_str->valuestring);
      if (cmd_args) {
        code_action.command.arguments = cJSON_Duplicate(cmd_args, true);
      }
      code_action.has_command = true;
      // If title is missing at root, try to get it from command
      if (code_action.title[0] == '\0') {
        cJSON* cmd_title = cJSON_GetObjectItem(command_item, "title");
        if (cJSON_IsString(cmd_title)) {
          snprintf(code_action.title, 200, "%s", cmd_title->valuestring);
        }
      }
    }
  }

  return code_action;
}

void LSP_destroyCodeAction(LSP_CodeAction* code_action) {
  if (!code_action) {
    return;
  }
  LSP_destroyWorkspaceEdit(&code_action->edit);
  if (code_action->command.arguments) {
    cJSON_Delete(code_action->command.arguments);
    code_action->command.arguments = NULL;
  }
}

void LSP_initDiagnosticList(LSP_DiagnosticList* list) {
  list->items = NULL;
  list->size = 0;
}

void LSP_destroyDiagnosticList(LSP_DiagnosticList* list) {
  if (!list) {
    return;
  }
  if (list->items) {
    for (int i = 0; i < list->size; i++) {
      LSP_destroyDiagnostic(list->items + i);
    }
    free(list->items);
    list->items = NULL;
  }
  list->size = 0;
}

void LSP_initCodeActionList(LSP_CodeActionList* list) {
  list->items = NULL;
  list->size = 0;
}

void LSP_destroyCodeActionList(LSP_CodeActionList* list) {
  if (!list) {
    return;
  }
  if (list->items) {
    for (int i = 0; i < list->size; i++) {
      LSP_destroyCodeAction(list->items + i);
    }
    free(list->items);
    list->items = NULL;
  }
  list->size = 0;
}

// LSP-19: build the canonical answer to a server-originated REQUEST (the
// packet must carry method+id; workspace/applyEdit is NOT handled here — the
// dispatcher answers it with the module context). Returns a NEW cJSON
// response object the caller owns (print / send / delete):
//   - "id": the request's id item echoed verbatim (LSP-16 contract — string
//     and numeric ids both survive the echo, so the server can match its own
//     request);
//   - window/showMessageRequest -> "result": null: the sanctioned minimal ack
//     (the editor has no modal choice-prompt infrastructure; answering with an
//     error instead would stall servers that await a pick);
//   - client/registerCapability / client/unregisterCapability -> "result":
//     null: ack-and-ignore — the editor implements no dynamic capability
//     registration, so there is no bookkeeping to do;
//   - anything else -> "error": {"code": -32601, "message": "MethodNotFound"}
//     per JSON-RPC 2.0. Pre-fix unknown requests got "result": null, which
//     tells a well-behaved server the call SUCCEEDED.
// Returns NULL only on OOM.
cJSON* LSP_buildServerRequestAnswer(cJSON* packet) {
  char* method = LSP_getPacketMethod(packet);
  cJSON* id_item = cJSON_GetObjectItem(packet, "id");

  cJSON* response = cJSON_CreateObject();
  if (response == NULL) {
    return NULL;
  }
  cJSON_AddStringToObject(response, "jsonrpc", "2.0");
  if (id_item != NULL) {
    cJSON_AddItemToObject(response, "id", cJSON_Duplicate(id_item, true));
  }

  if (strcmp(method, "window/showMessageRequest") == 0 ||
      strcmp(method, "client/registerCapability") == 0 ||
      strcmp(method, "client/unregisterCapability") == 0) {
    cJSON_AddNullToObject(response, "result");
  }
  else {
    cJSON* error = cJSON_CreateObject();
    if (error == NULL) {
      cJSON_Delete(response);
      return NULL;
    }
    cJSON_AddNumberToObject(error, "code", -32601);
    cJSON_AddStringToObject(error, "message", "MethodNotFound");
    cJSON_AddItemToObject(response, "error", error);
  }
  return response;
}

// LSP-16: `id_item` is the REQUEST's "id" item, echoed verbatim (type
// preserved) so the server can match its own request — servers may originate
// requests with string ids; a blind numeric conversion rewrote them into
// garbage. NULL id_item (unreachable from the wire: REQUEST packets always
// carry an id) sends an id-less response.
void LSP_sendResponse(LSP_Server* server, cJSON* id_item, cJSON* result) {
  cJSON* response = cJSON_CreateObject();
  cJSON_AddStringToObject(response, "jsonrpc", "2.0");
  if (id_item != NULL) {
    cJSON_AddItemToObject(response, "id", cJSON_Duplicate(id_item, true));
  }
  if (result) {
    cJSON_AddItemToObject(response, "result", result);
  }
  else {
    cJSON_AddNullToObject(response, "result");
  }

  char* text = cJSON_PrintUnformatted(response);
  LSP_sendPacket(server, NULL, text, LSP_RESPONSE);
  free(text);
  cJSON_Delete(response);
}

void LSP_requestExecuteCommand(LSP_Server* lsp, char* file_name, LSP_Command* command) {
  if (lsp == NULL) {
    return;
  }
  cJSON* request_content = cJSON_CreateObject();
  cJSON_AddStringToObject(request_content, "command", command->command);
  if (command->arguments) {
    cJSON_AddItemToObject(request_content, "arguments", cJSON_Duplicate(command->arguments, true));
  }

  LSP_PacketID id = LSP_sendPacketWithJSON(lsp, "workspace/executeCommand", request_content, LSP_REQUEST);
  if (id != 0) {
    LSP_addResponseContext(lsp, id, "workspace/executeCommand", file_name, NULL);
  }

  cJSON_Delete(request_content);
}

LSP_Location LSP_getLocationOf(char* file_name, LSP_Range range) {
  LSP_Location location;
  location.file_name = LSP_getTextDocumentIdentifierOf(file_name);
  location.range = range;
  return location;
}

cJSON* LSP_getJSONLocation(char* file_name, LSP_Range range) {
  cJSON* location = cJSON_CreateObject();

  char uri[URI_MAX];
  getLocalURI(file_name, uri);
  cJSON_AddStringToObject(location, "uri", uri);

  cJSON* range_json = LSP_getJSONRange(range);
  cJSON_AddItemToObject(location, "range", range_json);

  return location;
}

LSP_Location LSP_getLocationFromJSON(cJSON* json) {
  LSP_TextDocumentIdentifier text_id = LSP_getTextDocumentIdentifierFromJSON(cJSON_GetObjectItem(json, "uri"));
  LSP_Range range = LSP_getRangeFromJSON(cJSON_GetObjectItem(json, "range"));

  return LSP_getLocationOf(text_id.file_name, range);
}

void LSP_destroyLocation(LSP_Location* location) { LSP_destroyTextDocumentIdentifier(&location->file_name); }


// Internal helper for handling Location and LocationLink
LSP_Location LSP_getLocationOrLocationLinkFromJSON_internal(cJSON* json) {
  cJSON* uri_obj = cJSON_GetObjectItem(json, "uri");
  if (uri_obj == NULL) {
    uri_obj = cJSON_GetObjectItem(json, "targetUri");
  }

  // we abstract the range system to just save the range where to jump. Prioritizing precises ranges.
  cJSON* range_obj = cJSON_GetObjectItem(json, "range");
  if (range_obj == NULL) {
    range_obj = cJSON_GetObjectItem(json, "targetSelectionRange");
  }
  if (range_obj == NULL) {
    range_obj = cJSON_GetObjectItem(json, "targetRange");
  }

  char* uri = cJSON_GetStringValue(uri_obj);
  char decoded_path[PATH_MAX];
  if (!decodeFileURI(uri, decoded_path, PATH_MAX)) {
    decoded_path[0] = '\0';
  }

  LSP_TextDocumentIdentifier text_id;
  snprintf(text_id.file_name, sizeof(text_id.file_name), "%s", decoded_path);
  LSP_Range range = LSP_getRangeFromJSON(range_obj);

  return (LSP_Location){.file_name = text_id, .range = range};
}

void LSP_getLocationArrayFromJSON(cJSON* json, LSP_LocationArray* array) {
  if (json == NULL || cJSON_IsNull(json)) {
    array->size = 0;
    array->items = NULL;
    return;
  }

  if (cJSON_IsArray(json)) {
    int count = cJSON_GetArraySize(json);
    array->size = count;
    array->items = malloc(sizeof(LSP_Location) * count);
    for (int i = 0; i < count; i++) {
      cJSON* item = cJSON_GetArrayItem(json, i);
      // Handle Location or LocationLink
      cJSON* uri = cJSON_GetObjectItem(item, "uri");
      if (uri == NULL) {
        // LocationLink has targetUri instead
        uri = cJSON_GetObjectItem(item, "targetUri");
      }
      cJSON* range = cJSON_GetObjectItem(item, "range");
      if (range == NULL) {
        // LocationLink has targetRange or targetSelectionRange
        range = cJSON_GetObjectItem(item, "targetRange");
      }

      array->items[i] = LSP_getLocationOrLocationLinkFromJSON_internal(item);
    }
  }
  else {
    array->size = 1;
    array->items = malloc(sizeof(LSP_Location));
    array->items[0] = LSP_getLocationOrLocationLinkFromJSON_internal(json);
  }
}


void LSP_destroyLocationArray(LSP_LocationArray* array) {
  if (array->items) {
    for (int i = 0; i < array->size; i++) {
      LSP_destroyLocation(array->items + i);
    }
    free(array->items);
    array->items = NULL;
  }
  array->size = 0;
}


void initDiagnostic(LSP_Diagnostic* diagnostic) {
  diagnostic->code[0] = '\0';
  diagnostic->message[0] = '\0';
  diagnostic->codeDescription[0] = '\0';
  diagnostic->tags[0] = LSP_DIAG_TAG_NONE;
  diagnostic->severity = LSP_DIAG_SEVERITY_NONE;
  diagnostic->source[0] = '\0';
}

LSP_Diagnostic LSP_getDiagnosticOf(LSP_Range range) {
  LSP_Diagnostic diagnostic;
  initDiagnostic(&diagnostic);
  diagnostic.range = range;
  return diagnostic;
}

cJSON* LSP_getJSONDiagnostic(LSP_Range range) {
  cJSON* diagnostic = cJSON_CreateObject();
  cJSON_AddItemToObject(diagnostic, "range", LSP_getJSONRange(range));
  return diagnostic;
}

LSP_Diagnostic LSP_getDiagnosticFromJSON(cJSON* json) {
  LSP_Diagnostic diagnostic;
  initDiagnostic(&diagnostic);

  diagnostic.range = LSP_getRangeFromJSON(cJSON_GetObjectItem(json, "range"));

  cJSON* code = cJSON_GetObjectItem(json, "code");
  if (code) {
    if (cJSON_GetStringValue(code)) {
      snprintf(diagnostic.code, MESSAGE_LENGTH, "%s", cJSON_GetStringValue(code));
    }
  }

  cJSON* severity = cJSON_GetObjectItem(json, "severity");
  if (severity) {
    diagnostic.severity = (int)cJSON_GetNumberValue(severity);
  }

  cJSON* message = cJSON_GetObjectItem(json, "message");
  if (message) {
    if (cJSON_GetStringValue(message)) {
      snprintf(diagnostic.message, MESSAGE_LENGTH, "%s", cJSON_GetStringValue(message));
    }
  }

  cJSON* codeDescription = cJSON_GetObjectItem(json, "codeDescription");
  if (codeDescription) {
    if (cJSON_GetStringValue(codeDescription)) {
      snprintf(diagnostic.codeDescription, MESSAGE_LENGTH, "%s", cJSON_GetStringValue(codeDescription));
    }
  }

  return diagnostic;
}

void LSP_destroyDiagnostic(LSP_Diagnostic* diagnostic) {}


void LSP_getCompletionListFromJSON(cJSON* json, LSP_CompletionList* list) {
  assert(json != NULL);

  if (cJSON_IsArray(json)) {
    list->isIncomplete = false;
    LSP_getCompletionArrayFromJSON(json, &list->completions);
  }
  else {
    // isIncomplete
    cJSON* isIncompleteItem = cJSON_GetObjectItem(json, "isIncomplete");
    list->isIncomplete = !(isIncompleteItem == NULL || cJSON_IsFalse(isIncompleteItem));

    LSP_getCompletionArrayFromJSON(cJSON_GetObjectItem(json, "items"), &list->completions);
  }
}


void LSP_getCompletionArrayFromJSON(cJSON* json, LSP_CompletionArray* array) {
  array->items = NULL;
  array->size = 0;

  if (json == NULL) {
    return;
  }

  array->size = cJSON_GetArraySize(json);
  array->items = malloc(array->size * sizeof(LSP_CompletionItem));
  for (int i = 0; i < array->size; i++) {
    LSP_getCompletionItemFromJSON(cJSON_GetArrayItem(json, i), array->items + i);
  }
}


void LSP_getCompletionItemFromJSON(cJSON* json, LSP_CompletionItem* item) {
  assert(item != NULL);

  // defaults
  item->detail[0] = '\0';
  item->description[0] = '\0';
  item->kind = ct_Text;
  item->documentation[0] = '\0';
  item->documentationType = dt_PLAIN_TEXT;
  item->is_text_edit = false;
  item->additionalTextEdits = NULL;
  item->additionalTextEditsSize = 0;

  // copy the label
  assert(cJSON_GetObjectItem(json, "label") != NULL);
  snprintf(item->label, METHOD_MAX_LENGTH, "%s", cJSON_GetStringValue(cJSON_GetObjectItem(json, "label")));

  // fill if present labelDetails
  cJSON* tmp_item;
  if ((tmp_item = cJSON_GetObjectItem(json, "labelDetails")) != NULL) {
    cJSON* tmp_item_2;
    if ((tmp_item_2 = cJSON_GetObjectItem(tmp_item, "detail")) != NULL) {
      snprintf(item->detail, METHOD_MAX_LENGTH, "%s", cJSON_GetStringValue(tmp_item_2));
    }
    if ((tmp_item_2 = cJSON_GetObjectItem(tmp_item, "description")) != NULL) {
      // LSP-12: "description" is char[MESSAGE_LENGTH] (4092) — bound the copy by
      // the field's real size, not METHOD_MAX_LENGTH (200), to stop gratuitously
      // truncating long server descriptions.
      snprintf(item->description, sizeof(item->description), "%s", cJSON_GetStringValue(tmp_item_2));
    }
  }

  // fill if present detail
  // LSP-12: query the completion item ROOT object — mainstream servers (gopls,
  // rust-analyzer, pyright) put "detail" at the top level of the item. Pre-fix
  // this block re-queried tmp_item (the "labelDetails" sub-object, or NULL when
  // absent), double-copying labelDetails.detail and never reading the root one.
  if ((tmp_item = cJSON_GetObjectItem(json, "detail")) != NULL) {
    snprintf(item->detail, METHOD_MAX_LENGTH, "%s", cJSON_GetStringValue(tmp_item));
  }

  // fill if present kind
  if ((tmp_item = cJSON_GetObjectItem(json, "kind")) != NULL) {
    item->kind = cJSON_GetNumberValue(tmp_item);
  }

  // fill if present the documentation
  if ((tmp_item = cJSON_GetObjectItem(json, "documentation"))) {
    if (cJSON_IsString(tmp_item)) {
      snprintf(item->documentation, MESSAGE_LENGTH, "%s", cJSON_GetStringValue(tmp_item));
    }
    else {
      item->documentationType = cJSON_GetNumberValue(cJSON_GetObjectItem(tmp_item, "kind"));
      snprintf(item->documentation, MESSAGE_LENGTH, "%s", cJSON_GetStringValue(cJSON_GetObjectItem(tmp_item, "value")));
    }
  }

  // fill if present sortText
  if ((tmp_item = cJSON_GetObjectItem(json, "sortText"))) {
    snprintf(item->sortText, METHOD_MAX_LENGTH, "%s", cJSON_GetStringValue(tmp_item));
  }
  else {
    strncpy(item->sortText, item->label, METHOD_MAX_LENGTH);
  }

  // fill if present filterText
  if ((tmp_item = cJSON_GetObjectItem(json, "filterText"))) {
    snprintf(item->filterText, METHOD_MAX_LENGTH, "%s", cJSON_GetStringValue(tmp_item));
  }
  else {
    strncpy(item->filterText, item->label, METHOD_MAX_LENGTH);
  }

  // fill if present insertText
  if ((tmp_item = cJSON_GetObjectItem(json, "insertText"))) {
    snprintf(item->insertText, METHOD_MAX_LENGTH, "%s", cJSON_GetStringValue(tmp_item));
  }
  else {
    strncpy(item->insertText, item->label, METHOD_MAX_LENGTH);
  }

  // fill if present textEdit
  if ((tmp_item = cJSON_GetObjectItem(json, "textEdit"))) {
    item->text_edit = LSP_getTextEditFromJSON(tmp_item);
    // LSP-10: a malformed textEdit (no usable "newText"/"range") parses into a
    // skip marker (new_text == NULL); do not mark the item editable so
    // executeLSPCompletion falls back to the plain insertText replacement
    // instead of applying the broken edit.
    item->is_text_edit = (item->text_edit.new_text != NULL);
  }

  if ((tmp_item = cJSON_GetObjectItem(json, "additionalTextEdits"))) {
    item->additionalTextEditsSize = cJSON_GetArraySize(tmp_item);
    item->additionalTextEdits = malloc(item->additionalTextEditsSize * sizeof(LSP_TextEdit));
    for (int i = 0; i < item->additionalTextEditsSize; i++) {
      item->additionalTextEdits[i] = LSP_getTextEditFromJSON(cJSON_GetArrayItem(tmp_item, i));
    }
  }
}

void LSP_destroyCompletionItem(LSP_CompletionItem* item) {
  if (item->is_text_edit) {
    LSP_destroyTextEdit(item->text_edit);
  }
  for (int j = 0; j < item->additionalTextEditsSize; j++) {
    LSP_destroyTextEdit(item->additionalTextEdits[j]);
  }
  free(item->additionalTextEdits);
  item->additionalTextEdits = NULL;
  item->additionalTextEditsSize = 0;
}


void LSP_destroyCompletionList(LSP_CompletionList* completion_list) {
  if (!completion_list) {
    return;
  }
  for (int i = 0; i < completion_list->completions.size; i++) {
    LSP_destroyCompletionItem(completion_list->completions.items + i);
  }
  free(completion_list->completions.items);

  // defaults
  completion_list->isIncomplete = false;
  completion_list->completions.items = NULL;
  completion_list->completions.size = 0;
}


void LSP_getHoverFromJSON(cJSON* json, LSP_Hover* hover_list) {
  if (!json || cJSON_IsNull(json)) {
    hover_list->size = 0;
    hover_list->contents = NULL;
    hover_list->is_range = false;
    return;
  }

  cJSON* range = cJSON_GetObjectItem(json, "range");
  if (range) {
    hover_list->range = LSP_getRangeFromJSON(range);
    hover_list->is_range = true;
  }
  else {
    hover_list->is_range = false;
  }

  cJSON* contents = cJSON_GetObjectItem(json, "contents");
  if (cJSON_IsArray(contents)) {
    int array_size = cJSON_GetArraySize(contents);
    hover_list->contents = malloc(sizeof(LSP_MarkedString) * array_size);
    int valid_count = 0;
    for (int i = 0; i < array_size; i++) {
      LSP_getMarkedStringFromJSON(cJSON_GetArrayItem(contents, i), &hover_list->contents[valid_count]);
      if (hover_list->contents[valid_count].value[0] != '\0') {
        valid_count++;
      }
    }
    hover_list->size = valid_count;
  }
  else {
    hover_list->size = 1;
    hover_list->contents = malloc(sizeof(LSP_MarkedString));
    LSP_getMarkedStringFromJSON(contents, &hover_list->contents[0]);
    if (hover_list->contents[0].value[0] == '\0') {
      hover_list->size = 0;
    }
  }
}

void LSP_getMarkedStringFromJSON(cJSON* json, LSP_MarkedString* item) {
  item->value[0] = '\0';
  item->documentationType = dt_PLAIN_TEXT;

  if (cJSON_IsString(json)) {
    snprintf(item->value, MESSAGE_LENGTH, "%s", cJSON_GetStringValue(json));
  }
  else if (cJSON_IsObject(json)) {
    cJSON* kind = cJSON_GetObjectItem(json, "kind");
    cJSON* value = cJSON_GetObjectItem(json, "value");
    if (kind && value) {
      // MarkupContent
      if (strcmp(cJSON_GetStringValue(kind), "markdown") == 0) {
        item->documentationType = dt_MARKDOWN;
      }
      snprintf(item->value, MESSAGE_LENGTH, "%s", cJSON_GetStringValue(value));
    }
    else if (value) {
      // MarkedString with { language, value }

      /* TODO handle MarkedString as a markdown documentationType with
       *  * The pair of a language and a value is an equivalent to markdown:
       *  ```${language}
       *  ${value}
       *  ```
       */
      snprintf(item->value, MESSAGE_LENGTH, "%s", cJSON_GetStringValue(value));
    }
  }
}

void LSP_destroyHover(LSP_Hover* hover_list) {
  if (!hover_list) {
    return;
  }
  if (hover_list->contents) {
    free(hover_list->contents);
    hover_list->contents = NULL;
  }
  hover_list->size = 0;
  hover_list->is_range = false;
}

void LSP_getSignatureHelpFromJSON(cJSON* json, LSP_SignatureHelp* help) {
  if (!json) {
    return;
  }
  help->activeSignature = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(json, "activeSignature"));
  help->activeParameter = (int)cJSON_GetNumberValue(cJSON_GetObjectItem(json, "activeParameter"));

  cJSON* signatures_json = cJSON_GetObjectItem(json, "signatures");
  help->signatures_size = cJSON_GetArraySize(signatures_json);
  help->signatures = malloc(sizeof(LSP_SignatureInformation) * help->signatures_size);

  for (int i = 0; i < help->signatures_size; i++) {
    cJSON* sig_json = cJSON_GetArrayItem(signatures_json, i);
    LSP_SignatureInformation* sig = &help->signatures[i];

    sig->label[0] = '\0';
    sig->documentation[0] = '\0';

    cJSON* label = cJSON_GetObjectItem(sig_json, "label");
    if (cJSON_IsString(label)) {
      snprintf(sig->label, sizeof(sig->label), "%s", label->valuestring);
    }

    cJSON* doc = cJSON_GetObjectItem(sig_json, "documentation");
    if (cJSON_IsString(doc)) {
      snprintf(sig->documentation, sizeof(sig->documentation), "%s", doc->valuestring);
    }
    else if (cJSON_IsObject(doc)) {
      snprintf(sig->documentation, sizeof(sig->documentation), "%s", cJSON_GetStringValue(cJSON_GetObjectItem(doc, "value")));
    }

    cJSON* params_json = cJSON_GetObjectItem(sig_json, "parameters");
    sig->parameters_size = cJSON_GetArraySize(params_json);
    sig->parameters = malloc(sizeof(LSP_ParameterInformation) * sig->parameters_size);

    for (int j = 0; j < sig->parameters_size; j++) {
      cJSON* param_json = cJSON_GetArrayItem(params_json, j);
      LSP_ParameterInformation* param = &sig->parameters[j];
      param->label[0] = '\0';
      param->documentation[0] = '\0';
      param->start = -1;
      param->end = -1;

      cJSON* p_label = cJSON_GetObjectItem(param_json, "label");
      if (cJSON_IsString(p_label)) {
        snprintf(param->label, sizeof(param->label), "%s", p_label->valuestring);
      }
      else if (cJSON_IsArray(p_label) && cJSON_GetArraySize(p_label) == 2) {
        param->start = (int)cJSON_GetNumberValue(cJSON_GetArrayItem(p_label, 0));
        param->end = (int)cJSON_GetNumberValue(cJSON_GetArrayItem(p_label, 1));

        // If offsets are provided, we can extract the label from the signature label
        if (param->start >= 0 && param->end > param->start && param->end <= (int)strlen(sig->label)) {
          int len = param->end - param->start;
          if (len >= MESSAGE_LENGTH) {
            len = MESSAGE_LENGTH - 1;
          }
          strncpy(param->label, sig->label + param->start, len);
          param->label[len] = '\0';
        }
      }

      cJSON* p_doc = cJSON_GetObjectItem(param_json, "documentation");
      if (cJSON_IsString(p_doc)) {
        snprintf(param->documentation, sizeof(param->documentation), "%s", p_doc->valuestring);
      }
      else if (cJSON_IsObject(p_doc)) {
        snprintf(param->documentation, sizeof(param->documentation), "%s", cJSON_GetStringValue(cJSON_GetObjectItem(p_doc, "value")));
      }
    }

    cJSON* active_param = cJSON_GetObjectItem(sig_json, "activeParameter");
    if (active_param) {
      sig->activeParameter = (int)cJSON_GetNumberValue(active_param);
    }
    else {
      sig->activeParameter = -1;
    }
  }
}

void LSP_destroySignatureHelp(LSP_SignatureHelp* help) {
  if (!help) {
    return;
  }
  for (int i = 0; i < help->signatures_size; i++) {
    free(help->signatures[i].parameters);
  }
  free(help->signatures);
  help->signatures = NULL;
  help->signatures_size = 0;
}


//// -------- Receive Functions --------

bool LSP_dispatchOnReceive(LSP_Server* lsp, void (*dispatcher)(cJSON* packet, LSP_Server* lsp, void* payload),
                           void* payload) {
  if (!LSP_isServerReady(lsp)) {
    return false;
  }

  cJSON* packet = LSP_readPacketAsJSON(lsp, false);
  if (packet == NULL) {
    return false;
  }
  if (dispatcher != NULL) {
    dispatcher(packet, lsp, payload);
  }
  cJSON_Delete(packet);

  return true;
}


//// -------- Send Functions --------

// LSP-14: defined in lsp_emitter.c (`int global_version = 2;`) — the single
// wire-version counter shared by didOpen and didChange.
extern int global_version;

void LSP_notifyLspFileDidOpen(LSP_Server* lsp, char* file_name, char* file_content) {
  if (lsp == NULL) {
    return;
  }
  cJSON* request_content = cJSON_CreateObject();

  // LSP-14: take the version from the shared monotonic counter instead of a
  // hardcoded 1: a document reopened after didClose never regresses below a
  // version the server already saw for that URI (the counter is bumped on
  // every didChange, so reopen versions keep increasing across the session).
  cJSON* text_document = LSP_getJSONTextDocumentItem(file_name, lsp->language, global_version++, file_content);
  cJSON_AddItemToObject(request_content, "textDocument", text_document);


  LSP_sendPacketWithJSON(lsp, "textDocument/didOpen", request_content, LSP_NOTIFICATION);

  cJSON_Delete(request_content);
}


void LSP_notifyLspFileDidClose(LSP_Server* lsp, char* file_name) {
  if (lsp == NULL) {
    return;
  }
  cJSON* request_content = cJSON_CreateObject();

  cJSON* text_document = LSP_getJSONTextDocumentIdentifier(file_name);
  cJSON_AddItemToObject(request_content, "textDocument", text_document);


  LSP_sendPacketWithJSON(lsp, "textDocument/didClose", request_content, LSP_NOTIFICATION);

  cJSON_Delete(request_content);
}


void LSP_notifyLspFileDidChange(LSP_Server* lsp, char* file_name, cJSON* array_of_changes, int version) {
  if (lsp == NULL) {
    return;
  }
  cJSON* request_content = cJSON_CreateObject();

  cJSON* text_document = LSP_getJSONTextDocumentIdentifierVersionned(file_name, version);
  cJSON_AddItemToObject(request_content, "textDocument", text_document);
  cJSON_AddItemToObject(request_content, "contentChanges", array_of_changes);

  // LSP-07: coalescing key = the document URI. While the server initializes,
  // every keystroke on a big file queues a full-text didChange; with this key
  // only the latest change per URI stays queued instead of one entry (and one
  // full-text snapshot) per keystroke.
  char uri[URI_MAX];
  getLocalURI(file_name, uri);
  lsp_sendPacketWithJSONKey(lsp, "textDocument/didChange", request_content, LSP_NOTIFICATION, uri);

  cJSON_Delete(request_content);
}


void LSP_requestCompletion(LSP_Server* lsp, char* file_name, LSP_Position pos) {
  if (lsp == NULL) {
    return;
  }
  cJSON* request_content = cJSON_CreateObject();

  cJSON* text_document = LSP_getJSONTextDocumentIdentifier(file_name);
  cJSON_AddItemToObject(request_content, "textDocument", text_document);

  cJSON* position = LSP_getJSONPosition(pos);
  cJSON_AddItemToObject(request_content, "position", position);

  LSP_PacketID id = LSP_sendPacketWithJSON(lsp, "textDocument/completion", request_content, LSP_REQUEST);
  if (id != 0) {
    LSP_addResponseContext(lsp, id, "textDocument/completion", file_name, NULL);
  }

  cJSON_Delete(request_content);
}


void LSP_requestHover(LSP_Server* lsp, char* file_name, LSP_Position pos) {
  if (lsp == NULL) {
    return;
  }
  cJSON* request_content = cJSON_CreateObject();

  cJSON* text_document = LSP_getJSONTextDocumentIdentifier(file_name);
  cJSON_AddItemToObject(request_content, "textDocument", text_document);

  cJSON* position_json = LSP_getJSONPosition(pos);
  cJSON_AddItemToObject(request_content, "position", position_json);

  LSP_PacketID id = LSP_sendPacketWithJSON(lsp, "textDocument/hover", request_content, LSP_REQUEST);
  if (id != 0) {
    LSP_Position* p = malloc(sizeof(LSP_Position));
    *p = pos;
    LSP_addResponseContext(lsp, id, "textDocument/hover", file_name, p);
  }

  cJSON_Delete(request_content);
}


char* LSP_getMethodForGotoType(LSP_GOTO_TYPE goto_type) {
  switch (goto_type) {
    case LSP_GOTO_DECLARATION:
      return "textDocument/declaration";
    case LSP_GOTO_DEFINITION:
      return "textDocument/definition";
    case LSP_GOTO_TYPE_DEFINITION:
      return "textDocument/typeDefinition";
    case LSP_GOTO_IMPLEMENTATION:
      return "textDocument/implementation";
    case LSP_FIND_REFERENCE:
      return "textDocument/references";
  }
  assert(false);
}

void LSP_requestGoto(LSP_Server* lsp, char* file_name, LSP_Position pos, LSP_GOTO_TYPE goto_type) {
  if (lsp == NULL) {
    return;
  }
  char* goto_method = LSP_getMethodForGotoType(goto_type);

  cJSON* request_content = cJSON_CreateObject();

  cJSON* text_document = LSP_getJSONTextDocumentIdentifier(file_name);
  cJSON_AddItemToObject(request_content, "textDocument", text_document);

  cJSON* position_json = LSP_getJSONPosition(pos);
  cJSON_AddItemToObject(request_content, "position", position_json);

  // little tweakfor find_reference which is not strictly following the same API
  if (goto_type == LSP_FIND_REFERENCE) {
    cJSON* context = cJSON_CreateObject();
    cJSON_AddBoolToObject(context, "includeDeclaration", true);
    cJSON_AddItemToObject(request_content, "context", context);
  }

  LSP_PacketID id = LSP_sendPacketWithJSON(lsp, goto_method, request_content, LSP_REQUEST);
  if (id != 0) {
    GotoContext* goto_payload = malloc(sizeof(GotoContext));
    goto_payload->pos = pos;
    goto_payload->goto_type = goto_type;
    LSP_addResponseContext(lsp, id, goto_method, file_name, goto_payload);
  }

  cJSON_Delete(request_content);
}

void LSP_requestFormatting(LSP_Server* lsp, char* file_name, LSP_FormattingOptions options) {
  if (lsp == NULL) {
    return;
  }
  cJSON* request_content = cJSON_CreateObject();

  cJSON* text_document = LSP_getJSONTextDocumentIdentifier(file_name);
  cJSON_AddItemToObject(request_content, "textDocument", text_document);

  cJSON* formatting_options = cJSON_CreateObject();
  cJSON_AddNumberToObject(formatting_options, "tabSize", options.tabSize);
  cJSON_AddBoolToObject(formatting_options, "insertSpaces", options.insertSpaces);
  cJSON_AddBoolToObject(formatting_options, "trimTrailingWhitespace", options.trimTrailingWhitespace);
  cJSON_AddBoolToObject(formatting_options, "insertFinalNewline", options.insertFinalNewline);
  cJSON_AddBoolToObject(formatting_options, "trimFinalNewlines", options.trimFinalNewlines);

  cJSON_AddItemToObject(request_content, "options", formatting_options);

  LSP_PacketID id = LSP_sendPacketWithJSON(lsp, "textDocument/formatting", request_content, LSP_REQUEST);
  if (id != 0) {
    LSP_addResponseContext(lsp, id, "textDocument/formatting", file_name, NULL);
  }

  cJSON_Delete(request_content);
}

void LSP_requestOnTypeFormatting(LSP_Server* lsp, char* file_name, LSP_Position pos, char* ch,
                                 LSP_FormattingOptions options) {
  if (lsp == NULL) {
    return;
  }
  cJSON* request_content = cJSON_CreateObject();

  cJSON* text_document = LSP_getJSONTextDocumentIdentifier(file_name);
  cJSON_AddItemToObject(request_content, "textDocument", text_document);

  cJSON* position = LSP_getJSONPosition(pos);
  cJSON_AddItemToObject(request_content, "position", position);
  cJSON_AddStringToObject(request_content, "ch", ch);

  cJSON* formatting_options = cJSON_CreateObject();
  cJSON_AddNumberToObject(formatting_options, "tabSize", options.tabSize);
  cJSON_AddBoolToObject(formatting_options, "insertSpaces", options.insertSpaces);
  cJSON_AddBoolToObject(formatting_options, "trimTrailingWhitespace", options.trimTrailingWhitespace);
  cJSON_AddBoolToObject(formatting_options, "insertFinalNewline", options.insertFinalNewline);
  cJSON_AddBoolToObject(formatting_options, "trimFinalNewlines", options.trimFinalNewlines);

  cJSON_AddItemToObject(request_content, "options", formatting_options);

  LSP_PacketID id = LSP_sendPacketWithJSON(lsp, "textDocument/onTypeFormatting", request_content, LSP_REQUEST);
  if (id != 0) {
    LSP_addResponseContext(lsp, id, "textDocument/onTypeFormatting", file_name, NULL);
  }

  cJSON_Delete(request_content);
}

void LSP_requestSignatureHelp(LSP_Server* lsp, char* file_name, LSP_Position pos) {
  if (lsp == NULL) {
    return;
  }
  char* method = "textDocument/signatureHelp";
  cJSON* params = LSP_getJSONTextDocumentPositionParams(file_name, pos);

  LSP_PacketID id = LSP_sendPacketWithJSON(lsp, method, params, LSP_REQUEST);
  if (id != 0) {
    LSP_addResponseContext(lsp, id, method, file_name, NULL);
  }

  cJSON_Delete(params);
}

cJSON* LSP_getJSONDiagnosticFull(LSP_Diagnostic* diag) {
  cJSON* diagnostic = cJSON_CreateObject();
  cJSON_AddItemToObject(diagnostic, "range", LSP_getJSONRange(diag->range));
  cJSON_AddNumberToObject(diagnostic, "severity", diag->severity);
  if (diag->code[0]) {
    cJSON_AddStringToObject(diagnostic, "code", diag->code);
  }
  if (diag->source[0]) {
    cJSON_AddStringToObject(diagnostic, "source", diag->source);
  }
  cJSON_AddStringToObject(diagnostic, "message", diag->message);
  return diagnostic;
}

void LSP_requestCodeAction(LSP_Server* lsp, char* file_name, LSP_Range range, LSP_Diagnostic* diagnostics,
                           int diagnostics_count) {
  if (lsp == NULL) {
    return;
  }
  cJSON* request_content = cJSON_CreateObject();
  cJSON_AddItemToObject(request_content, "textDocument", LSP_getJSONTextDocumentIdentifier(file_name));
  cJSON_AddItemToObject(request_content, "range", LSP_getJSONRange(range));

  cJSON* context = cJSON_AddObjectToObject(request_content, "context");
  cJSON* diags_array = cJSON_AddArrayToObject(context, "diagnostics");
  for (int i = 0; i < diagnostics_count; i++) {
    cJSON_AddItemToArray(diags_array, LSP_getJSONDiagnosticFull(&diagnostics[i]));
  }

  LSP_PacketID id = LSP_sendPacketWithJSON(lsp, "textDocument/codeAction", request_content, LSP_REQUEST);
  if (id != 0) {
    LSP_addResponseContext(lsp, id, "textDocument/codeAction", file_name, NULL);
  }

  cJSON_Delete(request_content);
}

#include "clipboard_manager.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <stdlib.h>
#include <sys/poll.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "../data-management/file_management.h"
#include "../environnement/constants.h"
#include "tools.h"

int xclip = -1;
int wl_copy = -1;
int wl_paste = -1;
char* xclip_path;
char* wl_copy_path;
char* wl_paste_path;

// CO-13: per-copy sequence (with the pid it makes helper-mode temp file names
// unique across copies and processes).
static unsigned long clipboard_copy_seq = 0;

// CO-19: bound a single paste. MAX_SIZE_FILE_LOGIC (4 MB, dead code) is the
// repo's only historical buffer bound; a TUI buffer has no legitimate use for
// more, and wl-paste/xclip can emit arbitrarily much.
#define MAX_CLIPBOARD_PASTE_BYTES 4000000

// CO-04: the paste readers must never busy-spin on a stalled helper (dead X
// server holding xclip -out, Wayland compositor waiting for an owner with
// wl-paste -n): poll with a real timeout, bound a stall with a deadline on
// PROGRESS (reset on every byte read — an overall-duration deadline would
// truncate legitimate multi-MB pastes, insertion being the bottleneck), and
// kill the helper when the idle deadline expires.
#define CLIPBOARD_POLL_TIMEOUT_MS 50
#define CLIPBOARD_DEADLINE_MS 2000

// PR_SET_PDEATHSIG is specific to Linux. Other platforms can still run the
// clipboard helper without this extra child-process cleanup behavior.
static void setChildDeathSignal(void) {
  #ifdef __linux__
    prctl(PR_SET_PDEATHSIG, SIGTERM);
  #endif
}

static bool isWaylandSession(void) {
  const char* wayland_display = getenv("WAYLAND_DISPLAY");
  return wayland_display != NULL && wayland_display[0] != '\0';
}

// CO-04: stall deadline (idle gap, monotonic) — a stalled helper must never
// freeze the key handler; on expiry the helper is killed and the paste
// returns gracefully with whatever arrived. Refreshed on every byte read.
static void clipboardDeadline(struct timespec* deadline) {
  clock_gettime(CLOCK_MONOTONIC, deadline);
  deadline->tv_sec += CLIPBOARD_DEADLINE_MS / 1000;
  long nsec = deadline->tv_nsec + (CLIPBOARD_DEADLINE_MS % 1000) * 1000000L;
  deadline->tv_sec += nsec / 1000000000L;
  deadline->tv_nsec = nsec % 1000000000L;
}

static bool clipboardDeadlinePassed(const struct timespec* deadline) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return now.tv_sec > deadline->tv_sec ||
         (now.tv_sec == deadline->tv_sec && now.tv_nsec >= deadline->tv_nsec);
}

// CO-04/CO-19: kill the helper before reaping it on any early exit — a stalled
// helper would block waitpid forever, and a helper still writing would block
// on the pipe we closed.
static void reapClipboardChild(pid_t child_pid, bool* child_is_dead, int* child_status) {
  if (child_pid <= 0 || *child_is_dead) {
    return;
  }
  kill(child_pid, SIGKILL);
  while (waitpid(child_pid, child_status, 0) == -1 && errno == EINTR) {
  }
  *child_is_dead = true;
}

static bool getClipboardFilePath(char* out_path, size_t out_size) {
  char dir[PATH_MAX];
  if (!getAlwideRuntimeDir(dir, sizeof(dir), "clipboard")) {
    return false;
  }
  int n = snprintf(out_path, out_size, "%s/last_clip", dir);
  return n > 0 && (size_t)n < out_size;
}

void updateXClipVars() {
  if (xclip == -1) {
    xclip_path = whereis("xclip");
    xclip = xclip_path != NULL;
  }
}

void updateWlCopyVars() {
  if (wl_copy == -1) {
    wl_copy_path = whereis("wl-copy");
    wl_copy = wl_copy_path != NULL;
  }
}

void updateWlPasteVars() {
  if (wl_paste == -1) {
    wl_paste_path = whereis("wl-paste");
    wl_paste = wl_paste_path != NULL;
  }
}

/* Double-fork so clipboard daemons (wl-copy/xclip) detach without leaving zombies. */
static bool spawnDetachedClipboardWriter(const char* exe_path, char* const argv[], const char* clip_file) {
  pid_t pid = fork();
  if (pid < 0) {
    return false;
  }
  if (pid == 0) {
    pid_t grandchild = fork();
    if (grandchild < 0) {
      _exit(1);
    }
    if (grandchild == 0) {
      int dev_null_fd = open("/dev/null", O_WRONLY);
      if (dev_null_fd >= 0) {
        dup2(dev_null_fd, STDOUT_FILENO);
        dup2(dev_null_fd, STDERR_FILENO);
        if (dev_null_fd > STDERR_FILENO) {
          close(dev_null_fd);
        }
      }

      int clip_fd = open(clip_file, O_RDONLY | O_NOFOLLOW);
      if (clip_fd < 0) {
        _exit(1);
      }
      // CO-13: unique per-copy file — unlink right after opening: the open fd
      // (dup'd to stdin below) keeps the content alive until the helper exits,
      // and no later save can touch this name again.
      unlink(clip_file);
      dup2(clip_fd, STDIN_FILENO);
      if (clip_fd > STDERR_FILENO) {
        close(clip_fd);
      }

      /* Do NOT call setChildDeathSignal() (PR_SET_PDEATHSIG) here: the intermediate
       * parent exits immediately for double-fork detachment, which would kill the grandchild. */

      execv(exe_path, argv);
      _exit(1);
    }
    _exit(0);
  }
  while (waitpid(pid, NULL, 0) == -1 && errno == EINTR) {
  }
  return true;
}

bool saveToClipBoard(Cursor begin, Cursor end) {
  if (cursor_is_disabled(begin) || cursor_is_disabled(end)) {
    return true;
  }

  if (cursor_eq(begin, end)) {
    return true;
  }

  if (cursor_le(end, begin)) {
    Cursor tmp = end;
    end = begin;
    begin = tmp;
  }

  updateWlCopyVars();
  updateXClipVars();

  char tmp_file[PATH_MAX];
  int fd;
  if (xclip || wl_copy) {
    // CO-13: helper mode hands the file to a DETACHED grandchild that can
    // outlive this call — never reuse one name across copies: a second Ctrl+C
    // truncated the file the first helper was still reading, feeding the
    // second copy's content to the first clipboard write.
    char clip_dir[PATH_MAX];
    if (!getAlwideRuntimeDir(clip_dir, sizeof(clip_dir), "clipboard")) {
      return false;
    }
    fd = -1;
    for (int attempt = 0; attempt < 32 && fd < 0; attempt++) {
      int n = snprintf(tmp_file, sizeof(tmp_file), "%s/last_clip.%lu.%lu", clip_dir,
                       (unsigned long)getpid(), (unsigned long)(++clipboard_copy_seq));
      if (n <= 0 || (size_t)n >= sizeof(tmp_file)) {
        return false;
      }
      fd = open(tmp_file, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
      if (fd < 0 && errno != EEXIST) {
        return false;
      }
    }
    if (fd < 0) {
      return false;
    }
  }
  else {
    // Fallback mode (no helper): the fixed last_clip name IS the paste-side
    // contract (openClipboardReader reads it synchronously; no detached
    // reader exists), so reuse is safe and required.
    if (!getClipboardFilePath(tmp_file, sizeof(tmp_file))) {
      return false;
    }
    fd = open(tmp_file, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0) {
      return false;
    }
  }

  FILE* f_out = fdopen(fd, "w");
  if (f_out == NULL) {
    close(fd);
    if (xclip || wl_copy) {
      unlink(tmp_file);
    }
    return false;
  }

  while (cursor_lt(begin, end)) {
    // may improve performance.
    begin = moveRight(begin);
    if (begin.line_id.absolute_column == 0) {
      printChar_U8(f_out, readChar_U8FromCharArray("\n"));
    }
    else {
      printChar_U8(f_out, getCharForLineIdentifier(begin.line_id));
    }
  }
  fclose(f_out);

  // If xclip and wl-copy are not found just using last_clip file.
  if (xclip == false && wl_copy == false) {
    return false;
  }

  bool spawned = false;
  if (wl_copy == true && (isWaylandSession() || xclip == false)) {
    char* const argv[] = {wl_copy_path, NULL};
    spawned = spawnDetachedClipboardWriter(wl_copy_path, argv, tmp_file);
  }
  else if (xclip == true) {
    char* const argv[] = {xclip_path, "-selection", "clipboard", "-in", NULL};
    spawned = spawnDetachedClipboardWriter(xclip_path, argv, tmp_file);
  }
  if (!spawned) {
    unlink(tmp_file); // fork failed — no helper will consume the unique file.
  }

  return true;
}

static FILE* openClipboardReader(pid_t* out_child_pid) {
  updateWlPasteVars();
  updateXClipVars();

  int pipe_read[2];
  if (pipe(pipe_read) == -1) {
    *out_child_pid = 0;
    return NULL;
  }

  FILE* f = NULL;
  pid_t child_pid = 0;

  // prefer using wl_paste instead of xclip
  if (wl_paste == true && (isWaylandSession() || xclip == false)) {
    child_pid = fork();
    if (child_pid == 0) {
      dup2(pipe_read[1], STDOUT_FILENO);
      close(pipe_read[0]);
      close(pipe_read[1]);

      setChildDeathSignal();

      execl(wl_paste_path, wl_paste_path, "-n", NULL);
      exit(1);
    }
    close(pipe_read[1]);
    f = fdopen(pipe_read[0], "r");
  }
  else if (xclip == true) {
    child_pid = fork();
    if (child_pid == 0) {
      dup2(pipe_read[1], STDOUT_FILENO);
      close(pipe_read[0]);
      close(pipe_read[1]);

      setChildDeathSignal();

      execl(xclip_path, xclip_path, "-selection", "clipboard", "-out", NULL);
      exit(1);
    }
    close(pipe_read[1]);
    f = fdopen(pipe_read[0], "r");
  }
  else {
    close(pipe_read[0]);
    close(pipe_read[1]);
    // If xclip and wl_paste are not found just using last_clip file.
    char tmp_file[PATH_MAX];
    if (getClipboardFilePath(tmp_file, sizeof(tmp_file))) {
      int fd = open(tmp_file, O_RDONLY | O_NOFOLLOW);
      if (fd >= 0) {
        f = fdopen(fd, "r");
        if (f == NULL) {
          close(fd);
        }
      }
    }
    child_pid = 0;
  }

  *out_child_pid = child_pid;
  return f;
}

Cursor loadFromClipBoard(FileContainer* fc, bool* paste_error) {
  Cursor cursor = fc->cursor;
  pid_t child_pid = 0;
  FILE* f = openClipboardReader(&child_pid);
  if (f == NULL) {
    if (paste_error != NULL) {
      *paste_error = true;
    }
    return cursor;
  }

  bool child_is_dead = (child_pid <= 0);
  int child_status = 0;
  int fd = fileno(f);
  if (fd == -1) {
    fclose(f); // CO-04: graceful — no perror+exit on a broken descriptor.
    if (paste_error != NULL) {
      *paste_error = true;
    }
    return cursor;
  }

  struct pollfd fds[1];
  fds[0].fd = fd;
  fds[0].events = POLLIN;

  struct timespec deadline;
  clipboardDeadline(&deadline);

  unsigned char c; // CO-19: unsigned — a 0xFF byte must never look like EOF.
  long pasted = 0;
  bool timed_out = false;

  for (;;) {
    if (!child_is_dead && clipboardDeadlinePassed(&deadline)) {
      timed_out = true;
      break;
    }

    int polled = poll(fds, 1, CLIPBOARD_POLL_TIMEOUT_MS);
    if (polled < 0) {
      if (errno == EINTR) {
        continue;
      }
      fprintf(stderr, "read error in clipboard read\n");
      break; // CO-04: graceful — keep what we have; pre-fix this was exit(-1).
    }

    if (polled == 0) {
      if (child_is_dead) {
        break; // helper dead and pipe drained: the paste is complete.
      }
      // check the status of the child.
      pid_t terminated_pid = waitpid(child_pid, &child_status, WNOHANG);

      if (terminated_pid == -1) {
        if (errno == EINTR) {
          continue;
        }
        fprintf(stderr, "child management in clipboard failed.\n");
        perror("waitpid");
        break; // CO-04: graceful; pre-fix this was exit(-1).
      }
      // child is dead
      if (terminated_pid == child_pid) {
        child_is_dead = true;
      }
      continue;
    }

    int size = read(fd, &c, 1);
    if (size < 0 && errno == EINTR) {
      continue;
    }

    // EOF comes only from read()'s return — the old `c == EOF` test (a 0xFF
    // byte in a signed char) silently truncated the paste mid-stream (CO-19).
    if (size <= 0) {
      break;
    }

    // CO-19: bound a single paste; pre-fix a huge wl-paste output allocated
    // straight into the buffer (OOM).
    if (pasted >= MAX_CLIPBOARD_PASTE_BYTES) {
      break;
    }
    pasted++;
    clipboardDeadline(&deadline); // CO-04: progress resets the stall deadline.

    if (iscntrl(c)) { // c is unsigned char — well-defined argument (CO-19).
      if (c == '\n') {
        cursor = insertNewLineInLineC(cursor);
      }
      else if (c == 9) {
        Char_U8 ch;
        if (!LF_tab_use_space(fc->feature)) {
          ch.t[0] = '\t';
          cursor = insertCharInLineC(cursor, ch);
        }
        else {
          ch.t[0] = ' ';
          for (int i = 0; i < fc->feature->tabulation.size; i++) {
            cursor = insertCharInLineC(cursor, ch);
          }
        }
      }
    }
    else {
      Char_U8 ch = readChar_U8FromFdWithFirst(fd, c);
      cursor = insertCharInLineC(cursor, ch);
    }
  }

  fclose(f);
  reapClipboardChild(child_pid, &child_is_dead, &child_status);
  if (timed_out) {
    // CO-04: notify (the file's existing stderr pattern); the paste returns
    // gracefully with whatever arrived before the stall deadline.
    if (paste_error != NULL) {
      *paste_error = true;
    }
    fprintf(stderr, "clipboard helper stalled (no data for %d ms); %ld byte(s) pasted\n",
            CLIPBOARD_DEADLINE_MS, pasted);
  }

  return cursor;
}

int getClipboardText(char* buf, int max_len) {
  if (max_len <= 0 || buf == NULL) {
    return 0;
  }

  pid_t child_pid = 0;
  FILE* f = openClipboardReader(&child_pid);
  if (f == NULL) {
    return 0;
  }

  bool child_is_dead = (child_pid <= 0);
  int child_status = 0;
  int fd = fileno(f);
  if (fd == -1) {
    fclose(f); // CO-04: graceful.
    return 0;
  }

  struct pollfd fds[1];
  fds[0].fd = fd;
  fds[0].events = POLLIN;

  // CO-04: same deadline/poll-timeout contract as loadFromClipBoard — this is
  // the popup paste path (file_management.c), frozen by the same busy-spin.
  struct timespec deadline;
  clipboardDeadline(&deadline);

  unsigned char c; // CO-19: unsigned — a 0xFF byte must never look like EOF.
  int len = 0;
  bool timed_out = false;

  for (;;) {
    if (len >= max_len - 1) {
      break; // buffer full (pre-fix the waitpid below could block on a writer
             // stuck on the closed pipe — same freeze class as CO-04).
    }
    if (!child_is_dead && clipboardDeadlinePassed(&deadline)) {
      timed_out = true;
      break;
    }

    int polled = poll(fds, 1, CLIPBOARD_POLL_TIMEOUT_MS);
    if (polled < 0) {
      if (errno == EINTR) {
        continue;
      }
      fprintf(stderr, "read error in clipboard read\n");
      break; // CO-04: graceful.
    }

    if (polled == 0) {
      if (child_is_dead) {
        break; // No more bytes and child is dead.
      }
      // check the status of the child.
      pid_t terminated_pid = waitpid(child_pid, &child_status, WNOHANG);

      if (terminated_pid == -1) {
        if (errno == EINTR) {
          continue;
        }
        fprintf(stderr, "child management in clipboard failed.\n");
        perror("waitpid");
        break; // CO-04: graceful.
      }
      // child is dead
      if (terminated_pid == child_pid) {
        child_is_dead = true;
      }
      continue;
    }

    int size = read(fd, &c, 1);
    if (size < 0 && errno == EINTR) {
      continue;
    }

    // EOF comes only from read()'s return (CO-19: `c == EOF` truncated at 0xFF).
    if (size <= 0) {
      break;
    }

    buf[len++] = (char)c;
    clipboardDeadline(&deadline); // CO-04: progress resets the stall deadline.
  }

  buf[len] = '\0';

  fclose(f);
  reapClipboardChild(child_pid, &child_is_dead, &child_status);
  if (timed_out) {
    fprintf(stderr, "clipboard helper stalled (no data for %d ms); %d byte(s) pasted\n",
            CLIPBOARD_DEADLINE_MS, len);
  }

  return len;
}

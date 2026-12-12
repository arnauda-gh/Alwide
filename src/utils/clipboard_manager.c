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

// CO-19: bound a single paste. MAX_SIZE_FILE_LOGIC (4 MB, dead code) is the
// repo's only historical buffer bound; a TUI buffer has no legitimate use for
// more, and wl-paste/xclip can emit arbitrarily much.
#define MAX_CLIPBOARD_PASTE_BYTES 4000000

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
static void spawnDetachedClipboardWriter(const char* exe_path, char* const argv[], const char* clip_file) {
  pid_t pid = fork();
  if (pid < 0) {
    return;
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

  char tmp_file[PATH_MAX];
  if (!getClipboardFilePath(tmp_file, sizeof(tmp_file))) {
    return false;
  }

  int fd = open(tmp_file, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
  if (fd < 0) {
    return false;
  }

  FILE* f_out = fdopen(fd, "w");
  if (f_out == NULL) {
    close(fd);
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


  updateWlCopyVars();
  updateXClipVars();


  // If xclip and wl-copy are not found just using last_clip file.
  if (xclip == false && wl_copy == false) {
    return false;
  }

  if (wl_copy == true && (isWaylandSession() || xclip == false)) {
    char* const argv[] = {wl_copy_path, NULL};
    spawnDetachedClipboardWriter(wl_copy_path, argv, tmp_file);
  }
  else if (xclip == true) {
    char* const argv[] = {xclip_path, "-selection", "clipboard", "-in", NULL};
    spawnDetachedClipboardWriter(xclip_path, argv, tmp_file);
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

Cursor loadFromClipBoard(FileContainer* fc) {
  Cursor cursor = fc->cursor;
  pid_t child_pid = 0;
  FILE* f = openClipboardReader(&child_pid);
  if (f == NULL) {
    return cursor;
  }

  bool child_is_dead = (child_pid <= 0);
  int child_status;
  int fd = fileno(f);
  if (fd == -1) {
    perror("fileno");
  }

  struct pollfd fds[1];
  fds[0].fd = fd;
  fds[0].events = POLLIN;

  unsigned char c; // CO-19: unsigned — a 0xFF byte must never look like EOF.
  long pasted = 0;
  int are_byte_remaining;
  // read while pipe is filled and while child is not dead.
  while ((are_byte_remaining = poll(fds, 1, 0)) != 0 || child_is_dead == false) {
    if (are_byte_remaining == -1) {
      fprintf(stderr, "read error in clipboard read\n");
      exit(-1);
    }

    // Wait for new data or for child die
    if (are_byte_remaining == false) {
      if (child_is_dead == false) {
        // check the status of the child.
        pid_t terminated_pid = waitpid(child_pid, &child_status, WNOHANG);

        if (terminated_pid == -1) {
          fprintf(stderr, "child management in clipboard failed.\n");
          perror("waitpid");
          exit(-1);
        }
        // child is dead
        if (terminated_pid == child_pid) {
          child_is_dead = true;
        }
      }
      continue;
    }

    int size = read(fd, &c, 1);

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
  if (child_pid > 0 && !child_is_dead) {
    // CO-19: early exit (cap) — stop the helper before reaping: it would
    // otherwise block forever on a pipe we closed, or on a stalled stream.
    kill(child_pid, SIGKILL);
    waitpid(child_pid, &child_status, 0);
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
  int child_status;
  int fd = fileno(f);
  if (fd == -1) {
    perror("fileno");
  }

  struct pollfd fds[1];
  fds[0].fd = fd;
  fds[0].events = POLLIN;

  unsigned char c; // CO-19: unsigned — a 0xFF byte must never look like EOF.
  int len = 0;
  int are_byte_remaining;
  // read while pipe is filled and while child is not dead.
  while (len < max_len - 1) {
    are_byte_remaining = poll(fds, 1, 0);
    if (are_byte_remaining == -1) {
      fprintf(stderr, "read error in clipboard read\n");
      break;
    }

    // Wait for new data or for child to die
    if (are_byte_remaining == 0) {
      if (child_is_dead == false && child_pid > 0) {
        // check the status of the child.
        pid_t terminated_pid = waitpid(child_pid, &child_status, WNOHANG);

        if (terminated_pid == -1) {
          fprintf(stderr, "child management in clipboard failed.\n");
          perror("waitpid");
          break;
        }
        // child is dead
        if (terminated_pid == child_pid) {
          child_is_dead = true;
        }
      }
      else if (child_is_dead) {
        // No more bytes and child is dead
        break;
      }
      continue;
    }

    int size = read(fd, &c, 1);

    // EOF comes only from read()'s return (CO-19: `c == EOF` truncated at 0xFF).
    if (size <= 0) {
      break;
    }

    buf[len++] = (char)c;
  }

  buf[len] = '\0';

  fclose(f);
  if (child_pid > 0 && !child_is_dead) {
    // CO-19: buffer full / stream end — stop the helper before reaping (a
    // writer blocked on the closed pipe would deadlock waitpid forever).
    kill(child_pid, SIGKILL);
    waitpid(child_pid, &child_status, 0);
  }

  return len;
}

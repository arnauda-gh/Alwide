/*
 * repro_lsp01.c — Dynamic proof for LSP-01 (assert(false) abort on packets
 *                 without id/method) and LSP-05 (header-parse desync).
 *
 * Build:
 *   clang -g -D_SHOW_ERROR -fsanitize=address -Isrc -Ilib \
 *     -D_DEFAULT_SOURCE -D_XOPEN_SOURCE=600 $(pkg-config --cflags ncursesw) \
 *     analysis/repro/c/repro_lsp01.c \
 *     build/src/advanced/lsp/lsp_client.o build/lib/cjson/cJSON.o \
 *     -o analysis/repro/c/repro_lsp01 -lncursesw -ltinfo -lpthread
 *
 * Modes (run each as its own process; mode 1 aborts by design):
 *   ./repro_lsp01 getpackettype  -> LSP_getPacketType({"jsonrpc":"2.0","params":{}})
 *                                   => assert(false) => SIGABRT (exit 134)
 *   ./repro_lsp01 pipe           -> same packet framed over a real pipe through
 *                                   LSP_readPacketAsJSON (the live dispatcher path
 *                                   runBackgroundProcess->handleLspServers uses)
 *                                   => assert(false) => SIGABRT
 *   ./repro_lsp01 desync         -> LSP-05: one malformed header line, then a
 *                                   perfectly valid packet; both reads fail and the
 *                                   valid packet can never be reached (stream poisoned)
 */
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "advanced/lsp/lsp_client.h"

/* Stubs for tools/logger symbols referenced by lsp_client.o but not on our path. */
#include "utils/tools.h"
bool getAlwideLspLogPath(char* out_path, size_t out_size) { (void)out_path; (void)out_size; return false; }
void getLocalURI(char* realive_abs_path, char* uri) { (void)realive_abs_path; (void)uri; }
bool decodeFileURI(const char* src, char* dest, size_t dest_size) { (void)src; (void)dest; (void)dest_size; return false; }
char* whereis(const char* prog) { (void)prog; return NULL; }
#include "utils/logger.h"
void notifyUser(EditorContext* ctx, LogLevel level, const char* format, ...) { (void)ctx; (void)level; (void)format; }

static void mode_getpackettype(void) {
  cJSON* p = cJSON_Parse("{\"jsonrpc\":\"2.0\",\"params\":{}}");
  printf("[LSP-01] parsed packet without id/method; calling LSP_getPacketType ...\n");
  fflush(stdout);
  LSP_PACKET_TYPE t = LSP_getPacketType(p); /* must abort here in debug builds */
  printf("[LSP-01] UNEXPECTED: returned type %d, no abort\n", (int)t);
}

static void fill_server_pipe(LSP_Server* s) {
  memset(s, 0, sizeof(*s));
  int fds[2];
  if (pipe(fds) != 0) {
    perror("pipe");
    exit(2);
  }
  s->inpipefd[0] = fds[0];
  s->inpipefd[1] = fds[1];
  s->lock_initialized = true;
  pthread_mutex_init(&s->pending_lock, NULL);
}

static void mode_pipe(void) {
  LSP_Server server;
  fill_server_pipe(&server);

  const char body[] = "{\"jsonrpc\":\"2.0\",\"params\":{}}"; /* no id, no method */
  char frame[256];
  int n = snprintf(frame, sizeof(frame), "Content-Length: %zu\r\n\r\n%s", strlen(body), body);

  printf("[LSP-01] writing framed malformed packet over pipe (%d bytes) ...\n", n);
  fflush(stdout);
  ssize_t w = write(server.inpipefd[1], frame, n);
  (void)w;

  cJSON* p = LSP_readPacketAsJSON(&server, true); /* live dispatcher path */
  printf("[LSP-01] UNEXPECTED: LSP_readPacketAsJSON returned %p without abort\n", (void*)p);
}

static void mode_desync(void) {
  LSP_Server server;
  fill_server_pipe(&server);

  /* Malformed first header line, then a perfectly valid packet. */
  const char body[] = "{\"jsonrpc\":\"2.0\",\"method\":\"x\"}";
  char stream[512];
  int n = snprintf(stream, sizeof(stream), "GARBAGE\r\n\r\nContent-Length: %zu\r\n\r\n%s", strlen(body), body);

  ssize_t w = write(server.inpipefd[1], stream, n);
  (void)w;

  printf("[LSP-05] read #1 (expects the malformed-header stream to yield nothing) ...\n");
  fflush(stdout);
  cJSON* p1 = LSP_readPacketAsJSON(&server, true);
  printf("[LSP-05] read #1 -> %p\n", (void*)p1);

  printf("[LSP-05] read #2 (the VALID packet is next in the stream) ...\n");
  fflush(stdout);
  cJSON* p2 = LSP_readPacketAsJSON(&server, true);
  printf("[LSP-05] read #2 -> %p\n", (void*)p2);

  printf("[LSP-05] read #3 ...\n");
  fflush(stdout);
  cJSON* p3 = LSP_readPacketAsJSON(&server, true);
  printf("[LSP-05] read #3 -> %p\n", (void*)p3);

  bool desync = p1 == NULL && p2 == NULL && p3 == NULL;
  printf("[LSP-05] %s\n",
         desync ? "CONFIRMED: stream poisoned by one bad header; valid packet never parsed"
                : "NOT CONFIRMED");
}

int main(int argc, char** argv) {
  const char* mode = argc > 1 ? argv[1] : "getpackettype";
  if (!strcmp(mode, "getpackettype")) mode_getpackettype();
  else if (!strcmp(mode, "pipe")) mode_pipe();
  else if (!strcmp(mode, "desync")) mode_desync();
  else {
    fprintf(stderr, "usage: %s getpackettype|pipe|desync\n", argv[0]);
    return 2;
  }
  return 0;
}
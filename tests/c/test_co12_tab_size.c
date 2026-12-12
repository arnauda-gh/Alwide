// CO-12 discriminator (C-probe level -- the hang is e2e-observable only as a
// test timeout, so the parse/clamp contract is probed directly).
//
// tabulation.size from languages-features.json must be validated + clamped to
// [1, 16] AT PARSE (language_feature.c LF_loadLanguageFeatures). Consumers
// (io_manager.c loadFile tab expansion, editor_actions.c handleTabInsertion,
// clipboard_manager.c paste, editor_state.c recentering) loop `i < size` with
// no cap of their own, so a "size": 1000000000 entry (user-edited per README,
// or repo-shipped via CO-05) made Tab-press / file-open / paste enter
// effectively infinite insertion loops.
//
// Expected values are LITERALS (not LF_TAB_SIZE_* macros) so this probe also
// compiles against the PRE-fix source and fails there (raw 1000000000 != 16).
//
// Build/run: make test_co12 && ./build/test_co12   (exit 0 = PASS)
//   pre-fix : huge -> 1000000000, neg -> -3, zero -> 0 -> FAIL
//   post-fix: all clamped/rejected to the documented defaults -> PASS

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "advanced/lsp/lsp_handler.h"
#include "config/config.h"
#include "config/language_feature.h"
#include "io-management/workspace_settings.h"

// Stub globals normally defined in src/main.c (excluded from $(OBJECTS));
// same pattern as test_ts19_lang_id.c. LF_loadLanguageFeatures only touches
// `config` and `language_features`; notifyUser(NULL,...) logs to stderr
// (active_context is static NULL in logger.c -> no popup path).
int color_pair = 6;
int color_index = 20;
cJSON* config;
LF_LanguageFeatureList language_features;
ParserList parsers;
LSPServerLinkedList lsp_servers;
WorkspaceSettings workspace_settings;

static int write_fixture(const char* dir) {
  static const char* json =
      "["
      "{\"id\":\"huge\",\"tabulation\":{\"size\":1000000000,\"space\":true}},"
      "{\"id\":\"neg\",\"tabulation\":{\"size\":-3,\"space\":true}},"
      "{\"id\":\"zero\",\"tabulation\":{\"size\":0,\"space\":true}},"
      "{\"id\":\"ok8\",\"tabulation\":{\"size\":8,\"space\":true}},"
      "{\"id\":\"max16\",\"tabulation\":{\"size\":16,\"space\":true}},"
      "{\"id\":\"min1\",\"tabulation\":{\"size\":1,\"space\":true}},"
      "{\"id\":\"frac\",\"tabulation\":{\"size\":2.5,\"space\":true}},"
      "{\"id\":\"str\",\"tabulation\":{\"size\":\"abc\",\"space\":true}},"
      "{\"id\":\"missing\",\"tabulation\":{\"space\":true}}"
      "]";
  char path[PATH_MAX];
  snprintf(path, sizeof(path), "%s/languages-features.json", dir);
  FILE* f = fopen(path, "w");
  if (!f) {
    return -1;
  }
  fputs(json, f);
  fclose(f);
  return 0;
}

int main(void) {
  char tmpl[] = "/tmp/alwide_co12_probe_XXXXXX";
  char* dir = mkdtemp(tmpl);
  if (!dir) {
    perror("mkdtemp");
    return 1;
  }
  if (write_fixture(dir) != 0) {
    perror("fixture");
    return 1;
  }
  setenv("HOME", dir, 1);

  char cfg_json[PATH_MAX + 64];
  snprintf(cfg_json, sizeof(cfg_json), "{\"default_path\": \"%s\"}", dir);
  config = cJSON_Parse(cfg_json);
  if (!config) {
    printf("FAIL: fixture config did not parse\n");
    return 1;
  }

  LF_loadLanguageFeatures();

  if (language_features.size != 9) {
    printf("FAIL: loaded %d features, expected 9 (fixture load broken?)\n", language_features.size);
    return 1;
  }

  struct {
    const char* id;
    int expected;
  } cases[] = {
      {"huge", 16},    // 1000000000 -> clamp to max
      {"neg", 1},      // -3 -> clamp to min
      {"zero", 1},     // 0 -> clamp to min
      {"ok8", 8},      // untouched
      {"max16", 16},   // untouched boundary
      {"min1", 1},     // untouched boundary
      {"frac", 2},     // 2.5 non-integer -> default_feature size (2)
      {"str", 2},      // "abc" non-number -> default (2)
      {"missing", 2},  // no size key -> default (2)
  };
  int failures = 0;
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    LF_LanguageFeature* ft = LF_getFeatureById(cases[i].id);
    int got = ft ? LF_tab_size(ft) : -999;
    if (got != cases[i].expected) {
      printf("FAIL: %s tabulation.size = %d, expected %d\n", cases[i].id, got, cases[i].expected);
      failures++;
    }
  }

  destroyLanguageFeatureList(&language_features);
  cJSON_Delete(config);
  char path[PATH_MAX];
  snprintf(path, sizeof(path), "%s/languages-features.json", dir);
  unlink(path);
  rmdir(dir);

  if (failures > 0) {
    printf("FAIL: %d case(s)\n", failures);
    return 1;
  }
  printf("PASS: tabulation.size clamped to [1,16] and non-integer/NaN/missing rejected to default\n");
  return 0;
}
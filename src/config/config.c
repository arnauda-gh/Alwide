#include "config.h"

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../utils/logger.h"
#include "../utils/tools.h"

bool configExist() {
  char path[PATH_MAX];
  const char* home = getenv("HOME");
  if (!home) {
    return false;
  }
  snprintf(path, PATH_MAX, "%s/%s", home, CONFIG_PATH);

  FILE* f = fopen(path, "r");
  if (f == NULL) {
    return false;
  }
  fclose(f);
  return true;
}

void touchConfig() {
  const char* home = getenv("HOME");
  if (!home || home[0] == '\0') {
    return;
  }
  char dir_path[PATH_MAX];
  int n = snprintf(dir_path, sizeof(dir_path), "%s/%s", home, CONFIG_FOLDER);
  if (n > 0 && (size_t)n < sizeof(dir_path)) {
    mkdir_p(dir_path, 0700);
  }

  char file_path[PATH_MAX];
  n = snprintf(file_path, sizeof(file_path), "%s/%s", home, CONFIG_PATH);
  if (n > 0 && (size_t)n < sizeof(file_path)) {
    int fd = open(file_path, O_WRONLY | O_CREAT | O_NOFOLLOW, 0600);
    if (fd >= 0) {
      close(fd);
    }
  }
}

cJSON* loadConfig(bool allow_cwd_assets) {
  const char* home = getenv("HOME");
  const char* assets_env = getenv("ALWIDE_ASSETS_PATH");
  char path[PATH_MAX];

  if (!home) {
    return NULL;
  }

  if (configExist() == false) {
    touchConfig();

    snprintf(path, PATH_MAX, "%s/%s", home, CONFIG_PATH);
    notifyUser(NULL, LOG_INFO, "Generating default config to %s", path);

    FILE* f = fopen(path, "w");
    if (f == NULL) {
      notifyUser(NULL, LOG_ERROR, "ERROR opening config file.");
      return NULL;
    }

    // Determine the best default path for assets by checking for languages-features.json
    char default_assets_path[PATH_MAX];
    char check_path[PATH_MAX];

    if (assets_env != NULL && assets_env[0] != '\0') {
      snprintf(default_assets_path, sizeof(default_assets_path), "%s", assets_env);
    }
    else {
      bool cwd_hit = false;
      if (allow_cwd_assets) {
        /* CO-05: CWD ./assets is an explicit developer opt-in (CLI --dev-assets),
         * NOT a build-mode default: `make` ships debug builds as the documented
         * workflow, so a _SHOW_ERROR gate let `git clone evil && cd evil && al .`
         * pin the repo's assets (and its LSP "exe") into the persistent config. */
        char cwd[PATH_MAX];
        if (access("assets/languages-features.json", F_OK) == 0 && getcwd(cwd, sizeof(cwd)) != NULL) {
          snprintf(default_assets_path, sizeof(default_assets_path), "%s/assets", cwd);
          cwd_hit = true;
        }
      }
      if (!cwd_hit) {
        // 2. Check user config
        snprintf(check_path, sizeof(check_path), "%s/.config/alwide/languages-features.json", home);
        if (access(check_path, F_OK) == 0) {
          snprintf(default_assets_path, sizeof(default_assets_path), "~/.config/alwide");
        }
#ifdef DATADIR
        // 3. Check system-wide assets
        else {
          snprintf(check_path, sizeof(check_path), "%s/languages-features.json", DATADIR);
          if (access(check_path, F_OK) == 0) {
            snprintf(default_assets_path, sizeof(default_assets_path), "%s", DATADIR);
          }
          else {
            snprintf(default_assets_path, sizeof(default_assets_path), "~/.config/alwide");
          }
        }
#else
        else {
          snprintf(default_assets_path, sizeof(default_assets_path), "~/.config/alwide");
        }
#endif
      }
    }

    cJSON* default_cfg = cJSON_CreateObject();
    if (default_cfg != NULL) {
      cJSON_AddStringToObject(default_cfg, "default_path", default_assets_path);
      char* json_text = cJSON_Print(default_cfg);
      if (json_text != NULL) {
        fputs(json_text, f);
        fputc('\n', f);
        free(json_text);
      }
      cJSON_Delete(default_cfg);
    }
    fclose(f);
  }

  snprintf(path, PATH_MAX, "%s/%s", home, CONFIG_PATH);

  FILE* f = fopen(path, "rb");
  if (f == NULL) {
    return NULL;
  }

  struct stat st;
  if (fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > 10 * 1024 * 1024) {
    fclose(f);
    return NULL;
  }
  long fsize = (long)st.st_size;

  char* file_content = malloc((size_t)fsize + 1);
  if (!file_content) {
    fclose(f);
    return NULL;
  }

  size_t bytes_read = fread(file_content, 1, (size_t)fsize, f);
  fclose(f);

  file_content[bytes_read] = 0;

  cJSON* json = cJSON_Parse(file_content);

  free(file_content);

  /* CO-05: re-check ALWIDE_ASSETS_PATH on EVERY run (it used to be consulted
   * only inside the first-run generation branch, so later runs silently used
   * the baked default_path -- contradicting the documented top precedence).
   *
   * The override applies when the baked default_path is stale/missing (no
   * languages-features.json where it points). When the baked path is a VALID
   * assets dir it keeps precedence: the e2e harness ships a copied config
   * (default_path=~/.config/alwide) alongside ALWIDE_ASSETS_PATH=<repo assets>
   * and injects fixtures into the copied tree (TS-21 §6.3) -- flipping that
   * would silently reroute every injection test to the stock repo assets. */
  if (json != NULL && assets_env != NULL && assets_env[0] != '\0') {
    const char* baked = cJSON_GetStringValue(cJSON_GetObjectItem(json, "default_path"));
    bool baked_valid = false;
    if (baked != NULL && baked[0] != '\0') {
      char resolved[PATH_MAX];
      char check_path[PATH_MAX];
      resolvePath(resolved, sizeof(resolved), baked);
      snprintf(check_path, sizeof(check_path), "%s/languages-features.json", resolved);
      baked_valid = (access(check_path, F_OK) == 0);
    }
    if (!baked_valid) {
      cJSON_DeleteItemFromObject(json, "default_path");
      cJSON_AddStringToObject(json, "default_path", assets_env);
    }
  }

  return json;
}

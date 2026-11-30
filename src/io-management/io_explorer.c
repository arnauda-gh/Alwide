#include "io_explorer.h"

#include <assert.h>
#include <ctype.h>
#include <dirent.h>
#include <libgen.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

void initFolder(char* path, ExplorerFolder* folder) {
  folder->folders = NULL;
  folder->files = NULL;
  folder->folder_count = 0;
  folder->file_count = 0;
  snprintf(folder->path, sizeof(folder->path), "%s", path);
  folder->open = false;
  folder->discovered = false;
}

// strcmp with out case sensitive
int strcicmp(char const* a, char const* b) {
  for (;; a++, b++) {
    int d = tolower((unsigned char)*a) - tolower((unsigned char)*b);
    if (d != 0 || !*a) {
      return d;
    }
  }
}

void discoverFolder(ExplorerFolder* folder) {
  assert(folder != NULL);

  DIR* d;
  struct dirent* dir;
  d = opendir(folder->path);
  if (d) {
    while ((dir = readdir(d)) != NULL) {
      if (strcmp(dir->d_name, ".") != 0 && strcmp(dir->d_name, "..") != 0 && strcmp(dir->d_name, ".git") != 0 &&
          strcmp(dir->d_name, ".idea") != 0) {
        char abs_path[PATH_MAX];
        int n = snprintf(abs_path, sizeof(abs_path), "%s/%s", folder->path, dir->d_name);
        if (n < 0 || (size_t)n >= sizeof(abs_path)) {
          continue;
        }
        bool is_dir = (dir->d_type == DT_DIR);
        if (dir->d_type == DT_UNKNOWN) {
          struct stat st;
          if (lstat(abs_path, &st) == 0) {
            is_dir = S_ISDIR(st.st_mode);
          }
        }
        if (is_dir) {
          // Dir
          // reallocate for one new element.
          folder->folder_count++;
          ExplorerFolder* new_folders = realloc(folder->folders, sizeof(ExplorerFolder) * folder->folder_count);
          if (new_folders == NULL) {
            folder->folder_count--;
            continue;
          }
          folder->folders = new_folders;
          // insert in alphabet order
          int i = 0;
          for (; i < folder->folder_count - 1; i++) {
            if (strcicmp(dir->d_name, basename(folder->folders[i].path)) < 0) {
              break;
            }
          }
          memmove(folder->folders + i + 1, folder->folders + i,
                  (folder->folder_count - i - 1) * sizeof(ExplorerFolder));
          initFolder(abs_path, folder->folders + i);
        }
        else {
          /* Keep symlink paths un-dereferenced so Rename/Delete act on the link, not its target. */
          folder->file_count++;
          ExplorerFile* new_files = realloc(folder->files, sizeof(ExplorerFile) * folder->file_count);
          if (new_files == NULL) {
            folder->file_count--;
            continue;
          }
          folder->files = new_files;
          // insert in alphabet order
          int i = 0;
          for (; i < folder->file_count - 1; i++) {
            if (strcicmp(dir->d_name, basename(folder->files[i].path)) < 0) {
              break;
            }
          }
          memmove(folder->files + i + 1, folder->files + i, (folder->file_count - i - 1) * sizeof(ExplorerFile));
          snprintf(folder->files[i].path, sizeof(folder->files[i].path), "%s", abs_path);
        }
      }
    }
    closedir(d);
  }
  folder->discovered = true;
}


void destroyFolder(ExplorerFolder* folder) {
  if (folder == NULL) {
    return;
  }

  free(folder->files);
  for (int i = 0; i < folder->folder_count; i++) {
    destroyFolder(folder->folders + i);
  }
  free(folder->folders);
}

void reloadFolder(ExplorerFolder* folder) {
  if (folder == NULL) {
    return;
  }

  free(folder->files);
  for (int i = 0; i < folder->folder_count; i++) {
    destroyFolder(folder->folders + i);
  }
  free(folder->folders);

  folder->folders = NULL;
  folder->files = NULL;
  folder->folder_count = 0;
  folder->file_count = 0;
  folder->discovered = false;

  if (folder->open) {
    discoverFolder(folder);
  }
}


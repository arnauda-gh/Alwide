#ifndef DIR_SETTINGS_H
#define DIR_SETTINGS_H
#include <stdbool.h>

#include <cjson/cJSON.h>
#include "../core/features/navigation_history.h"
#include "../data-management/file_management.h"
#include "../terminal/term_handler.h"

#define DIR_WORKSPACE_NAME "workspace"

typedef struct Workspace {
  // Is used
  bool is_used;

  // UI Layout
  bool showing_opened_file_window;
  bool showing_file_explorer_window;
  int file_explorer_size;

  // Opened files.
  char** files;
  int file_count;
  int current_opened_file;

  // Dir path
  char* dir_path;

  // Navigation History
  int nav_back_size;
  NavigationLocation* nav_back_items;
  int nav_forward_size;
  NavigationLocation* nav_forward_items;
} Workspace;


void getWorkspaceForCurrentDir(Workspace* ws, FileContainer* files, int file_count, int current_file,
                               bool showing_opened_file_window, bool showing_file_explorer_window,
                               int file_explorer_size);

void destroyWorkspace(Workspace* ws);

void saveWorkspace(char* dir_path, Workspace* ws);

bool loadWorkspace(char* dir_path, Workspace* ws);

cJSON* WorkspaceToJSON(Workspace* ws);

void JSONToWorkspace(Workspace* ws, cJSON* json);

void setupWorkspace(Workspace* loaded_ws, int* file_count, char*** file_names, gui_Context* gui_context,
                    int* current_file_index);


#endif // DIR_SETTINGS_H

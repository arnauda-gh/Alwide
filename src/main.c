#include <assert.h>
#include <stdio.h>

#include "advanced/tree-sitter/tree_manager.h"
#include "config/config.h"
#include "config/language_feature.h"
#include "core/editor_context.h"
#include "core/editor_destroy.h"
#include "core/editor_init.h"
#include "core/editor_input.h"
#include "core/editor_render.h"
#include "core/editor_state.h"
#include "data-management/file_management.h"
#include "environnement/global_variables.h"
#include "environnement/setup.h"
#include "io-management/workspace_settings.h"
#include "terminal/highlight.h"
#include "terminal/key_management.h"
#include "terminal/term_handler.h"
#include "utils/logger.h"

// Global vars.
int color_pair = 6;
int color_index = 20;
cJSON* config;
LF_LanguageFeatureList language_features;
ParserList parsers;
LSPServerLinkedList lsp_servers;
WorkspaceSettings workspace_settings;


int main(int argc, char** argv) {
  CliOptions cli = parseCliArgs(argc, argv);
  /// --- Setup Program ---
  setupProgramEnvironnemnt();

  /// --- Init global vars ---
  // Load config
  config = loadConfig();
  // Language features
  LF_loadLanguageFeatures();
  // Parser Datas
  initParserList(&parsers);
  // LSP Datas
  initLSPServerList(&lsp_servers);
  setLSPServersDisabled(&lsp_servers, cli.disable_lsp);

  /// --- Initiate EditorContext ---
  EditorContext ctx;
  initDefaultContext(cli.file_count, &ctx);
  setActiveContext(&ctx);
  // init context structs
  whd_init(&ctx.highlight_descriptor);

  /// --- Init TUI ---
  // Init GUIContext
  gui_initGUIContext(&ctx.gui_context);
  // Init terminal with ncurses
  gui_initNCurses(&ctx.gui_context);

  /// --- Setup Workspace Settings ---
  setupWorkspace(&workspace_settings, &ctx.file_count, &cli.files, &ctx.gui_context, &ctx.current_file_index);
  if (workspace_settings.is_used) {
    restoreNavigationHistory(&ctx.nav_history, &workspace_settings);
  }

  /// --- Setup Opened Files ---
  if (!setupOpenedFiles(&ctx.file_count, cli.files, &ctx.files)) {
    // DM-13: unrecoverable OOM before the editor loop — no file container
    // exists; abort with an error instead of dereferencing NULL.
    fprintf(stderr, "FATAL: out of memory while setting up opened files.\r\n");
    endwin();
    return 1;
  }

  /// --- Setup File Explorer ---
  setupFileExplorer(&ctx);

  /// --- Main Loop ---
  while (true) {
    // automated behaviors
    runPostProcessing(&ctx);
    // update GUI
    runGuiUpdate(&ctx);

    // read from input stream
  read_input:;
    int key = readNextInput(&ctx);
    logInput(key);

    //// ---- BEGIN background / delayed operations BLOCK ----

    // run background tasks (notifications expiry, etc.)
    runBackgroundProcess(&ctx, &key);

    // if a background process ask to refresh local_vars we have to execute post processing
    if (ctx.refresh_local_vars) {
      // TM-03: run the post-processing pass NOW and FALL THROUGH to dispatch
      // the key that was already read below. The old `continue` jumped to the
      // top of the loop without re-queueing the key, silently eating it
      // whenever a background LSP response landed in the same iteration as a
      // keystroke (goto/refactor -> jumpToLocation -> openNewFile sets
      // refresh_local_vars even for an already-open file). runPostProcessing
      // is idempotent, so the next iteration's top-of-loop pass is a no-op;
      // dispatching here against the refreshed state is exactly what the
      // post-jump iteration would have done — minus the blocked re-read.
      runPostProcessing(&ctx);
    }

    //// ---- END background / delayed operations BLOCK ----

    // dispatch and process input
    EventLoopAction loopEnd = dispatchInput(&ctx, key);

    // process the loop end behavior
    switch (loopEnd) {
      case EVENT_QUIT:
        goto end;
      case EVENT_READ_INPUT:
        if (gui_doesGUINeedRepaint(&ctx.gui_context)) {
          continue;
        }
        goto read_input;
      case EVENT_CONTINUE:
        continue;
      default:
        assert(false);
    }
  }

  /// --- Editor Destroy ---
end:;
  if (cli.dump_state_path != NULL) {
    dumpEditorStateToJson(&ctx, cli.dump_state_path);
  }
  // release ressources
  finalizeEditor(&ctx);

  return 0;
}

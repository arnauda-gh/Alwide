CC=clang

# Default mode is debug
MODE ?= debug

# Target files for tracking configuration changes
BUILD_DIR=build
MODE_FILE=$(BUILD_DIR)/.mode
TRACK_FILE=$(BUILD_DIR)/.cflags

# Mode selection (CO-08):
#  - 'release' in ANY goal forces release mode. filter (not exact match):
#    `make release install` must select release too.
#  - otherwise `install` inherits the mode of the tracked previous build.
#  - otherwise the default (MODE ?= debug) applies; command line wins.
ifneq ($(filter release,$(MAKECMDGOALS)),)
  MODE = release
else ifneq ($(filter install,$(MAKECMDGOALS)),)
  LAST_MODE := $(shell cat $(MODE_FILE) 2>/dev/null)
  ifneq ($(LAST_MODE),)
    MODE = $(LAST_MODE)
  endif
endif

# `install` refuses to ship a debug+ASAN binary (CO-08): a fresh clone has no
# build/.mode, so plain `make install` would install the instrumented debug
# build. Force an explicit release build instead.
ifneq ($(filter install install-bin install-data,$(MAKECMDGOALS)),)
  ifneq ($(MODE),release)
    $(error make install requires a release build: run `make release install` first)
  endif
endif

# Set CFLAGS based on the selected mode
ifeq ($(MODE),release)
  MODE_CFLAGS = -DNDEBUG -O3
else
  MODE_CFLAGS = -g -D_SHOW_ERROR -fsanitize=address
endif

# Use pkg-config for dependencies
PKG_CONFIG ?= pkg-config
NCURSES_CFLAGS := $(shell $(PKG_CONFIG) --cflags ncursesw 2>/dev/null || echo "")
NCURSES_LIBS := $(shell $(PKG_CONFIG) --libs ncursesw 2>/dev/null || echo "-lncursesw -ltinfo")

# Options to use system-installed dependencies instead of bundled libraries in lib/
USE_SYSTEM_CJSON ?= 0
USE_SYSTEM_TREESITTER ?= 0
USE_SYSTEM_GRAMMARS ?= 0

# Compiler configurations based on options
ifeq ($(USE_SYSTEM_CJSON),1)
  CJSON_LIBS := $(shell $(PKG_CONFIG) --libs libcjson 2>/dev/null || echo "-lcjson")
  CJSON_CFLAGS := $(shell $(PKG_CONFIG) --cflags libcjson 2>/dev/null || echo "")
else
  CJSON_LIBS :=
  CJSON_CFLAGS := -Ilib
  LIB_C_CJSON := lib/cjson/cJSON.c
endif

ifeq ($(USE_SYSTEM_TREESITTER),1)
  TREESITTER_LIBS := $(shell $(PKG_CONFIG) --libs tree-sitter 2>/dev/null || echo "-ltree-sitter")
  TREESITTER_CFLAGS := $(shell $(PKG_CONFIG) --cflags tree-sitter 2>/dev/null || echo "")
else
  TREESITTER_LIBS :=
  TREESITTER_CFLAGS := -Ilib/tree-sitter/lib/src -Ilib/tree-sitter/lib/include
  LIB_C_TREESITTER := lib/tree-sitter/lib/src/lib.c
endif

CFLAGS = $(MODE_CFLAGS) $(CJSON_CFLAGS) $(TREESITTER_CFLAGS) -D_DEFAULT_SOURCE -D_XOPEN_SOURCE=600 $(NCURSES_CFLAGS) -DDATADIR=\"$(DATADIR)\"

# SC-01: SIMULATED_CURSOR build variant. Default 1 = the EDW draws its own
# cursor cell (printEditor_printCursor, A_STANDOUT); 0 = the hardware cursor is
# positioned/shown instead (move_physical_cursor). SIMULATED=0 appends
# -DSIMULATED_CURSOR=0; the value guard in constants.h keeps the default build
# identical to the old unconditional #define. Flipping the knob changes CFLAGS,
# so build/.cflags tracking (below) rebuilds the objects automatically.
SIMULATED ?= 1
ifeq ($(SIMULATED),0)
CFLAGS += -DSIMULATED_CURSOR=0
endif

# Write the mode and CFLAGS tracking files at parse time if they have changed
$(shell mkdir -p $(BUILD_DIR))
$(shell echo '$(MODE)' | cmp -s - $(MODE_FILE) || echo '$(MODE)' > $(MODE_FILE))
$(shell echo '$(CFLAGS)' | cmp -s - $(TRACK_FILE) || echo '$(CFLAGS)' > $(TRACK_FILE))

executable=al # manual lsp_test tool: build/lsp_test (not in test-c; spawns clangd)

# C sources files
SRC_MODULES= \
	src/data-management/encoding/utf8.c \
	src/data-management/encoding/utf16.c \
	src/data-management/utf_8_extractor.c \
	src/advanced/shared.c \
	src/data-management/file_structure.c \
	src/data-management/file_management.c \
	src/utils/tools.c \
	src/utils/logger.c \
	src/io-management/io_manager.c \
	src/terminal/key_management.c \
	src/utils/clipboard_manager.c \
	src/io-management/viewport_history.c \
	src/data-management/state_control.c \
	src/terminal/term_handler.c \
	src/terminal/term_control.c \
	src/terminal/kitty_protocol.c \
	src/io-management/io_explorer.c \
	src/advanced/lsp/lsp_client.c \
	src/advanced/tree-sitter/tree_manager.c \
	src/advanced/tree-sitter/tree_query.c \
	src/advanced/tree-sitter/tree_sitter_highlighter.c \
	src/advanced/theme.c \
	src/terminal/highlight.c \
	src/terminal/click_handler.c \
	src/terminal/windows/few.c \
	src/terminal/windows/edw.c \
	src/terminal/windows/ofw.c \
	src/terminal/windows/pow.c \
	src/terminal/windows/tpw.c \
	src/terminal/windows/popups/search_popup.c \
	src/terminal/windows/popups/quit_popup.c \
	src/terminal/windows/popups/save_as_popup.c \
	src/terminal/windows/popups/notification_popup.c \
	src/terminal/windows/popups/few_action_popup.c \
	src/terminal/windows/widgets/text_box.c \
	src/terminal/graphics_tools.c \
	src/terminal/windows/popups/language_popup.c \
	src/config/config.c \
	src/config/language_feature.c \
	src/io-management/workspace_settings.c \
	src/advanced/lsp/lsp_handler.c \
	src/advanced/lsp/lsp_notification_dispatcher.c \
	src/advanced/lsp/lsp_response_dispatcher.c \
	src/advanced/lsp/lsp_highlighter.c \
	src/advanced/lsp/lsp-features/lsp_completion.c \
	src/advanced/lsp/lsp-features/lsp_formatting.c \
	src/advanced/lsp/lsp-features/lsp_goto.c \
	src/advanced/lsp/lsp-features/lsp_hover.c \
	src/advanced/lsp/lsp-features/lsp_signature_help.c \
	src/advanced/lsp/lsp-features/lsp_code_action.c \
	src/advanced/lsp/lsp-features/lsp_tools.c \
	src/advanced/lsp/lsp_dispatcher.c \
	src/advanced/lsp/lsp_emitter.c \
	src/advanced/intelligence/auto_pairs.c \
	src/advanced/intelligence/search.c \
	src/advanced/intelligence/comments.c \
	src/advanced/intelligence/indentation.c \
	src/core/editor_context.c \
	src/core/features/navigation_history.c \
	src/core/editor_init.c \
	src/core/editor_cli.c \
	src/core/editor_state.c \
	src/core/editor_render.c \
	src/core/editor_lsp.c \
	src/core/editor_actions.c \
	src/core/editor_input.c \
	src/core/editor_destroy.c \
	src/environnement/setup.c

# C Library sources
LIB_C_MODULES = $(LIB_C_CJSON) $(LIB_C_TREESITTER)

ifeq ($(USE_SYSTEM_GRAMMARS),1)
  GRAMMAR_LIBS := -ltree-sitter-c \
                  -ltree-sitter-python \
                  -ltree-sitter-java \
                  -ltree-sitter-cpp \
                  -ltree-sitter-c-sharp \
                  -ltree-sitter-make \
                  -ltree-sitter-css \
                  -ltree-sitter-dart \
                  -ltree-sitter-go \
                  -ltree-sitter-javascript \
                  -ltree-sitter-json \
                  -ltree-sitter-bash \
                  -ltree-sitter-markdown \
                  -ltree-sitter-query \
                  -ltree-sitter-vhdl \
                  -ltree-sitter-lua \
                  -ltree-sitter-asm \
                  -ltree-sitter-html \
                  -ltree-sitter-latex \
                  -ltree-sitter-ini \
                  -ltree-sitter-yaml
  RUST_MODULES :=
else
  GRAMMAR_LIBS :=
  # Rust Libraries (keep as .rlib)
  RUST_MODULES= \
	lib/tree-sitter-c/target/release/libtree_sitter_c.rlib \
	lib/tree-sitter-python/target/release/libtree_sitter_python.rlib \
	lib/tree-sitter-java/target/release/libtree_sitter_java.rlib \
	lib/tree-sitter-cpp/target/release/libtree_sitter_cpp.rlib \
	lib/tree-sitter-c-sharp/target/release/libtree_sitter_c_sharp.rlib \
	lib/tree-sitter-make/target/release/libtree_sitter_make.rlib \
	lib/tree-sitter-css/target/release/libtree_sitter_css.rlib \
	lib/tree-sitter-dart/target/release/libtree_sitter_dart.rlib \
	lib/tree-sitter-go/target/release/libtree_sitter_go.rlib \
	lib/tree-sitter-javascript/target/release/libtree_sitter_javascript.rlib \
	lib/tree-sitter-json/target/release/libtree_sitter_json.rlib \
	lib/tree-sitter-bash/target/release/libtree_sitter_bash.rlib \
	lib/tree-sitter-markdown/target/release/libtree_sitter_md.rlib \
	lib/tree-sitter-query/target/release/libtree_sitter_tsquery.rlib \
	lib/tree-sitter-vhdl/target/release/libtree_sitter_vhdl.rlib \
	lib/tree-sitter-lua/target/release/libtree_sitter_lua.rlib \
	lib/tree-sitter-asm/target/release/libtree_sitter_asm.rlib \
	lib/tree-sitter-html/target/release/libtree_sitter_html.rlib \
	lib/tree-sitter-latex/target/release/libtree_sitter_latex.rlib \
	lib/tree-sitter-ini/target/release/libtree_sitter_ini.rlib \
	lib/tree-sitter-yaml/target/release/libtree_sitter_yaml.rlib
endif

# Map sources to objects in BUILD_DIR
OBJECTS = $(patsubst %.c, $(BUILD_DIR)/%.o, $(SRC_MODULES) $(LIB_C_MODULES))
DEPS = $(OBJECTS:.o=.d) $(BUILD_DIR)/src/main.d

SHARED_LIBS = $(NCURSES_LIBS) $(CJSON_LIBS) $(TREESITTER_LIBS) $(GRAMMAR_LIBS)

all: $(OBJECTS) $(RUST_MODULES) $(executable)

release: all

# Make all objects depend on mode and flags tracking files to trigger rebuild on configuration change
$(OBJECTS) $(BUILD_DIR)/src/main.o: $(MODE_FILE) $(TRACK_FILE)

lib/tree-sitter-markdown/tree-sitter-markdown/libtree-sitter-markdown.a:
	cd lib/tree-sitter-markdown/tree-sitter-markdown/ && tree-sitter generate && $(MAKE)

lib/tree-sitter-markdown/tree-sitter-markdown-inline/libtree-sitter-markdown-inline.a:
	cd lib/tree-sitter-markdown/tree-sitter-markdown-inline/ && tree-sitter generate && $(MAKE)

lib/tree-sitter-latex/target/release/libtree_sitter_latex.rlib:
	cd lib/tree-sitter-latex && (test -f src/parser.c || tree-sitter generate) && cargo build --release

%.rlib:
	cd  $(shell echo $@ | cut -d/ -f1-2) && cargo build --release

# Compilation rule for objects
$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

-include $(DEPS)

# C-probe discriminators (batch-D unit tests). Sources live in tests/c/ (next
# to the e2e suite), binaries are emitted into build/ (gitignored) — test-only
# code stays out of src/ and the repo root. -Isrc because the probes include
# production headers by src-relative paths; see each tests/c/*.c header note.
test_ts19: tests/c/test_ts19_lang_id.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_ts14: tests/c/test_ts14_action_none.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_ts15: tests/c/test_ts15_search_buffer.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_ts18: tests/c/test_ts18_highlight_capacity.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_co12: tests/c/test_co12_tab_size.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_co01: tests/c/test_co01_nav_restore.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_co17: tests/c/test_co17_is_dir.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_co11a: tests/c/test_co11a_atomic_settings.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_co20: tests/c/test_co20_log_gating.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_dm03: tests/c/test_dm03_paste_undo.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_dm04: tests/c/test_dm04_read_bounds.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_dm06: tests/c/test_dm06_utf8_readers.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_dm07: tests/c/test_dm07_utf8_ceiling.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_dm12: tests/c/test_dm12_stat_failure.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_dm14: tests/c/test_dm14_select_line.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_dm08: tests/c/test_dm08_cursor_index.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_dm09: tests/c/test_dm09_delete_line_cache.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_dm11: tests/c/test_dm11_insert_newline_fixed.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_dm17: tests/c/test_dm17_strict_lead.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_dm10: tests/c/test_dm10_delete_file_part.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_dm15: tests/c/test_dm15_iscntrl_cast.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_tm09: tests/c/test_tm09_count_string_frame.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_tm01: tests/c/test_tm01_print_bounds.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_tm11: tests/c/test_tm11_stale_repaint.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_tm12: tests/c/test_tm12_status_bar.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_tm06: tests/c/test_tm06_tpw_guard.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_tm07: tests/c/test_tm07_few_clamp.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_tm17: tests/c/test_tm17_pow_outside_click.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_tm14: tests/c/test_tm14_side_buttons.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_tm18: tests/c/test_tm18_popup_geometry.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

# SC-01 dual cursor-mode probes: ONE source compiled twice. test_sc_sim links
# the default (simulated-cell) objects; test_sc_real links an edw.o compiled
# with -DSIMULATED_CURSOR=0 (edw.c is the SIMULATED_CURSOR consumer, so only
# that one object needs the real variant) and compiles the probe with the same
# flag so its #if picks the real-mode assertions. A mode-mismatched build MUST
# fail the probe — that is the discrimination (see the probe header).
EDW_OBJ = $(BUILD_DIR)/src/terminal/windows/edw.o
EDW_REAL_OBJ = $(BUILD_DIR)/src/terminal/windows/edw.real.o

$(EDW_REAL_OBJ): src/terminal/windows/edw.c $(MODE_FILE) $(TRACK_FILE)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DSIMULATED_CURSOR=0 -MMD -MP -c $< -o $@

test_sc_sim: tests/c/test_sc_cursor_modes.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

test_sc_real: tests/c/test_sc_cursor_modes.c $(filter-out $(EDW_OBJ),$(OBJECTS)) $(EDW_REAL_OBJ) $(RUST_MODULES)
	$(CC) $(CFLAGS) -DSIMULATED_CURSOR=0 -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

# Build and run every C-probe discriminator (fail-fast).
test-c: test_ts14 test_ts15 test_ts18 test_ts19 test_dm03 test_dm04 test_dm06 test_dm07 test_dm08 test_dm09 test_dm10 test_dm11 test_dm12 test_dm14 test_dm15 test_dm17 test_tm09 test_tm01 test_tm11 test_tm12 test_tm06 test_tm07 test_tm17 test_tm14 test_tm18 test_sc_sim test_sc_real test_co12 test_co01 test_co17 test_co11a test_co20
	$(BUILD_DIR)/test_ts14 && $(BUILD_DIR)/test_ts15 && $(BUILD_DIR)/test_ts18 && $(BUILD_DIR)/test_ts19 && $(BUILD_DIR)/test_dm03 && $(BUILD_DIR)/test_dm04 && $(BUILD_DIR)/test_dm06 && $(BUILD_DIR)/test_dm07 && $(BUILD_DIR)/test_dm08 && $(BUILD_DIR)/test_dm09 && $(BUILD_DIR)/test_dm10 && $(BUILD_DIR)/test_dm11 && $(BUILD_DIR)/test_dm12 && $(BUILD_DIR)/test_dm14 && $(BUILD_DIR)/test_dm15 && $(BUILD_DIR)/test_dm17 && $(BUILD_DIR)/test_tm09 && $(BUILD_DIR)/test_tm01 && $(BUILD_DIR)/test_tm11 && $(BUILD_DIR)/test_tm12 && $(BUILD_DIR)/test_tm06 && $(BUILD_DIR)/test_tm07 && $(BUILD_DIR)/test_tm17 && $(BUILD_DIR)/test_tm14 && $(BUILD_DIR)/test_tm18 && $(BUILD_DIR)/test_sc_sim && $(BUILD_DIR)/test_sc_real && $(BUILD_DIR)/test_co12 $(BUILD_DIR)/test_co01 $(BUILD_DIR)/$(BUILD_DIR)/test_co17 $(BUILD_DIR)/test_co11a $(BUILD_DIR)/test_co20

al: $(BUILD_DIR)/src/main.o $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) $^ -o $@ $(SHARED_LIBS)

# e2e parallelism: 0 = runner default (min(cpu_count*5, 80)); override e.g. E2E_JOBS=8
E2E_JOBS ?= 0

test: al
	python3 tests/e2e/run_parallel.py --jobs $(E2E_JOBS)

test-serial: al
	PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover -s tests/e2e -p "test_*.py" -v

# Manual LSP smoke tool — NOT part of test-c (it spawns clangd and runs a
# ~10 s request loop; it needs a real LSP server). Source moved to tests/c/
# per the batch-D/E convention (test-only code out of src/).
lsp_test: tests/c/lsp_test.c $(OBJECTS) $(RUST_MODULES)
	$(CC) $(CFLAGS) -Isrc $^ -o $(BUILD_DIR)/$@ $(SHARED_LIBS)

clean:
	rm -rf $(BUILD_DIR) $(executable) lsp_test test_ts19 test_ts14 test_ts15 test_ts18 test_co12 test_co01 test_co17 test_co11a test_co20 test_dm03 test_dm04 test_dm06 test_dm07 test_dm08 test_dm09 test_dm10 test_dm11 test_dm12 test_dm14 test_dm15 test_dm17 test_tm09 test_tm01 test_tm11 test_tm12 test_tm06 test_tm07 test_tm17 test_tm14 test_tm18 *.o

clean_all: clean
	find . -type d -name "target" -exec rm -rf {} +


# Installation configuration
PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share/alwide

# Combined install target
install: install-bin install-data

# Install the binary
install-bin: al
	install -v -D al $(DESTDIR)$(BINDIR)/al

# Install system-wide assets
install-data:
	mkdir -p $(DESTDIR)$(DATADIR)
	cp -rv assets/* $(DESTDIR)$(DATADIR)/

# Initialize user-specific configuration (run as normal user)
install-config:
	mkdir -p $(HOME)/.config/alwide
	cp -rv assets/* $(HOME)/.config/alwide

.PHONY: all release clean clean_all install install-bin install-data install-config test test-serial test-c test_ts14 test_ts15 test_ts18 test_ts19 test_dm03 test_dm04 test_dm06 test_dm07 test_dm08 test_dm09 test_dm10 test_dm11 test_dm12 test_dm14 test_dm15 test_dm17 test_tm09 test_tm01 test_tm11 test_tm12 test_tm06 test_tm07 test_tm17 test_tm14 test_tm18 test_sc_sim test_sc_real test_co20

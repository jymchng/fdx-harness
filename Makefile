# fdx - Makefile
# Zero required dependencies: the terminal backend is self-contained.
# SQLite is used for persistence when sqlite3.h is present (auto-detected);
# otherwise a dependency-free session-file backend is compiled instead.
#
# Phase 2 builds two binaries:
#   fdx          TUI + session manager + CLI (a pure IPC client, PRD 14)
#   fdx-session  independent session process owning its UDS endpoint (PRD 5)

CC      ?= cc
CFLAGS  ?= -O2 -std=c17 -Wall -Wextra -Wshadow -Wno-unused-parameter -Isrc -D_GNU_SOURCE -MMD -MP
LDLIBS  ?= -pthread

# Release version shown by --version and the TUI header. Prefer the latest
# git tag (v4.0.35 -> 4.0.35); a tarball or a build without git keeps the
# major.minor fallback. Override with `make FDX_VERSION=...`.
FDX_VERSION ?= $(shell git describe --tags --abbrev=0 2>/dev/null | sed 's/^v//')
ifeq ($(strip $(FDX_VERSION)),)
override FDX_VERSION := 4.0
endif
override CFLAGS += -DFDX_VERSION='"$(FDX_VERSION)"'

SQLITE_H := $(wildcard /usr/include/sqlite3.h)
ifneq ($(SQLITE_H),)
  override CFLAGS += -DFDX_HAVE_SQLITE
  LDLIBS  += -lsqlite3
  STORAGE_SRC = src/storage_sqlite.c
else
  STORAGE_SRC = src/storage_flat.c
endif

# storage_sqlite.c without the macro keeps one half of the state elsewhere, as v4.0.36 did
ifneq ($(SQLITE_H),)
ifeq ($(findstring -DFDX_HAVE_SQLITE,$(CFLAGS)),)
$(error SQLite is used, but -DFDX_HAVE_SQLITE does not reach the compiler)
endif
endif

# Extra flags for compiling and linking (the sanitizer run sets them).
SAN ?=
override CFLAGS += $(SAN)

# ---- shared core (conversation, agent engine, tools, persistence) ----
CORE = src/util.c src/usagelog.c src/runopts.c src/text.c src/conversation.c src/syntax.c src/contextview.c src/diffutil.c src/permissions.c src/shellwords.c \
       src/input.c src/ux.c src/skills.c src/bundled_skills.c src/frontmatter.c src/yaml.c src/agents.c src/plugins.c src/pluginset.c src/styles.c src/config.c src/providers.c src/managed.c src/shellstate.c src/events.c src/log.c \
       src/auth.c src/mention.c src/notebook.c \
       src/agent/manager.c src/agent/checkpoint.c src/agent/engine.c src/agent/classifier.c src/agent/agent_hooks.c src/agent/elicit.c src/agent/tools.c src/agent/grep.c src/agent/bash.c src/agent/sandbox.c src/agent/boxnet.c src/agent/media.c src/agent/weburl.c src/agent/mcp.c src/agent/mcp_http.c src/agent/mcp_modern.c src/agent/mcp_oauth.c src/sha256.c src/agent/provider_mock.c \
       src/agent/provider_registry.c \
       src/agent/provider_http.c src/agent/http_retry.c \
       src/agent/model_discovery.c src/agent/codex.c \
       src/agent/prompt_cache.c src/agent/compact.c src/agent/usage.c src/agent/json_schema.c src/agent/effort.c src/agent/sysprompt.c src/agent/memory.c src/agent/automem.c src/agent/webtools.c src/agent/tasks.c src/agent/tool_schema.c src/agent/tool_search.c \
       src/engine/task_board.c src/engine/workspace.c src/engine/toolreg.c \
       src/engine/procmgr.c src/engine/schedule.c src/engine/goal.c src/engine/codeintel.c src/engine/approvals.c \
       src/engine/hooks.c src/trust.c src/worktree.c \
       src/engine/comm.c src/engine/review.c src/engine/integration.c \
       src/engine/persist.c src/engine/core.c src/engine/orchestrator.c \
	$(STORAGE_SRC)

# ---- runtime + IPC subsystems (PRD 4, 7-10) ----
RUNTIME = src/runtime/runtime_dir.c src/runtime/metadata.c src/runtime/discovery.c
IPC     = src/ipc/json.c src/ipc/framing.c src/ipc/socket.c src/ipc/server.c \
	  src/ipc/client.c src/ipc/protocol.c src/ipc/events.c

# ---- session process (PRD 5) ----
SESSION_SRC = src/session/session.c src/session/session_ipc.c \
	      src/session/session_agent.c src/session/session_main.c src/session/sidecar.c src/session/titles.c

# ---- TUI + manager + CLI (PRD 6, 13, 14, 20) ----
UI_SRC = src/main.c src/form.c src/cli.c src/config_cli.c src/mcp_cli.c src/plugin_cli.c src/plugin_store.c src/plugin_panel.c src/panel.c src/mcp_login.c src/account.c src/copyblocks.c src/purge.c src/keymap.c src/doctor.c src/app.c src/cmdtext.c src/fileindex.c src/headless.c src/headless_cmd.c src/render.c src/statusbar.c src/statusline.c src/term.c src/tui_client.c src/update.c \
	 src/session/manager.c src/session/persisted.c src/session/sidecar.c src/session/sweep.c src/session/respawn.c src/session/actions.c src/session/fdxsession.c

SRC = $(UI_SRC) $(CORE) $(RUNTIME) $(IPC)
SESSION_OBJ = $(SESSION_SRC:.c=.o) $(CORE:.c=.o) $(RUNTIME:.c=.o) $(IPC:.c=.o)
OBJ = $(SRC:.c=.o)
DEP = $(sort $(OBJ:.o=.d) $(SESSION_OBJ:.o=.d))

BIN = fdx
BIN_SESSION = fdx-session

all: $(BIN) $(BIN_SESSION)

$(BIN): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(BIN_SESSION): $(SESSION_OBJ)
	$(CC) $(CFLAGS) -o $@ $(SESSION_OBJ) $(LDLIBS)

%.o: %.c
	$(CC) $(CFLAGS) -c -o $@ $<

# ---- tests ----
TESTS = tests/test_util tests/test_text tests/test_diff tests/test_config \
	tests/test_permissions tests/test_permissions_engine \
	tests/test_conversation tests/test_storage \
	tests/test_runtime_dir tests/test_registry tests/test_json \
	tests/test_framing tests/test_ipc tests/test_sessions \
	tests/test_spawn \
	tests/test_recovery tests/test_security tests/test_stress \
	tests/test_taskboard tests/test_workspace tests/test_toolreg \
	tests/test_approvals tests/test_orchestrator tests/test_subagents \
	tests/test_background tests/test_plan_mode \
	tests/test_engine_ipc tests/test_recovery2 tests/test_ux tests/test_input \
	tests/test_skills tests/test_yaml \
	tests/test_prompt_cache tests/test_mcp tests/test_hooks tests/test_provider_retry \
	tests/test_tools_exec tests/test_media tests/test_fileindex tests/test_sweep tests/test_headless tests/test_agent_loop \
	tests/test_resume tests/test_rewind tests/test_checkpoint tests/test_contextview tests/test_tool_search tests/test_auth tests/test_model_discovery \
	tests/test_notebook tests/test_trust tests/test_update tests/test_cli tests/test_agents tests/test_plugins tests/test_effort tests/test_goal tests/test_classifier tests/test_statusline tests/test_keymap tests/test_form tests/test_panel tests/test_memory tests/test_worktree tests/test_tasks tests/test_schedule tests/test_sandbox tests/test_boxnet tests/test_managed tests/test_automem tests/test_copyblocks tests/test_persist

tests: $(TESTS)

# a model that does not answer is asked ten times, for minutes: not in a test
export CLAUDE_CODE_MAX_RETRIES ?= 2

# RUN: a command to start each suite with, such as one that limits its time
test: $(TESTS)
	@fail=0; for t in $(TESTS); do \
	  $(RUN) ./$$t || { echo "FAILED: $$t"; fail=1; }; \
	done; \
	pkill -9 -f -- '^[^ ]*fdx-session .*--runtime-dir /tmp/fdx[-_][a-z]' >/dev/null 2>&1 || true; \
	if [ $$fail = 0 ]; then echo "ALL TESTS PASSED"; else echo "TESTS FAILED"; exit 1; fi

tests/test_update: tests/test_update.c src/update.c src/sha256.c src/util.c src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_update.c src/update.c src/sha256.c src/util.c src/ipc/json.c $(LDLIBS)

tests/test_util: tests/test_util.c src/util.c src/log.c
	$(CC) $(CFLAGS) -o $@ tests/test_util.c src/util.c src/log.c $(LDLIBS)
tests/test_text: tests/test_text.c src/text.c src/util.c
	$(CC) $(CFLAGS) -o $@ tests/test_text.c src/text.c src/util.c $(LDLIBS)
tests/test_diff: tests/test_diff.c src/diffutil.c src/util.c
	$(CC) $(CFLAGS) -o $@ tests/test_diff.c src/diffutil.c src/util.c $(LDLIBS)
tests/test_config: tests/test_config.c src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/util.c src/runopts.c src/ipc/json.c src/ux.c src/text.c
	$(CC) $(CFLAGS) -o $@ tests/test_config.c src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/util.c src/runopts.c src/ipc/json.c src/ux.c src/text.c $(LDLIBS)
tests/test_permissions: tests/test_permissions.c src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/ux.c src/text.c src/permissions.c src/shellwords.c src/util.c src/runopts.c src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_permissions.c src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/ux.c src/text.c src/permissions.c src/shellwords.c src/util.c src/runopts.c src/ipc/json.c $(LDLIBS)
tests/test_conversation: tests/test_conversation.c src/conversation.c src/syntax.c src/text.c src/util.c src/ux.c src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_conversation.c src/conversation.c src/syntax.c src/text.c src/util.c src/ux.c src/ipc/json.c $(LDLIBS)
tests/test_ux: tests/test_ux.c src/ux.c src/input.c src/conversation.c src/syntax.c src/text.c src/util.c src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_ux.c src/ux.c src/input.c src/conversation.c src/syntax.c src/text.c src/util.c src/ipc/json.c $(LDLIBS)
tests/test_keymap: tests/test_keymap.c src/keymap.c src/term.c src/text.c src/util.c src/log.c src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_keymap.c src/keymap.c src/text.c src/util.c src/log.c src/ipc/json.c $(LDLIBS)
tests/test_form: tests/test_form.c src/form.c src/text.c src/util.c src/ipc/json.c src/form.h src/term.h
	$(CC) $(CFLAGS) -o $@ tests/test_form.c src/form.c src/text.c src/util.c src/ipc/json.c $(LDLIBS)
tests/test_panel: tests/test_panel.c src/panel.c src/panel.h src/input.c src/term.c src/text.c src/util.c
	$(CC) $(CFLAGS) -o $@ tests/test_panel.c src/panel.c src/input.c src/term.c src/text.c src/util.c $(LDLIBS)
tests/test_input: tests/test_input.c src/input.c src/term.c src/text.c src/util.c
	$(CC) $(CFLAGS) -o $@ tests/test_input.c src/input.c src/term.c src/text.c src/util.c $(LDLIBS)
AGENTS_SRC = src/agents.c src/plugins.c src/pluginset.c src/sha256.c src/frontmatter.c src/yaml.c src/permissions.c src/shellwords.c src/config.c src/providers.c src/managed.c src/engine/hooks.c \
	src/trust.c src/ux.c src/text.c src/util.c src/runopts.c src/ipc/json.c
tests/test_yaml: tests/test_yaml.c src/yaml.c src/util.c src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_yaml.c src/yaml.c src/util.c src/ipc/json.c $(LDLIBS)
tests/test_skills: tests/test_skills.c src/skills.c src/bundled_skills.c src/agent/effort.c $(AGENTS_SRC)
	$(CC) $(CFLAGS) -o $@ tests/test_skills.c src/skills.c src/bundled_skills.c src/agent/effort.c $(AGENTS_SRC) $(LDLIBS)
# what mcp.c needs, here and for its fuzz program
MCP_NEEDS = src/agent/mcp_http.c src/agent/mcp_modern.c src/agent/mcp_oauth.c src/auth.c src/agent/provider_registry.c src/agent/weburl.c $(AGENTS_SRC) src/log.c
tests/test_mcp: tests/test_mcp.c src/agent/mcp.c $(MCP_NEEDS)
	$(CC) $(CFLAGS) -o $@ tests/test_mcp.c src/agent/mcp.c $(MCP_NEEDS) $(LDLIBS)
tests/test_statusline: tests/test_statusline.c src/statusline.c src/engine/hooks.c src/text.c src/util.c src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_statusline.c src/statusline.c src/engine/hooks.c src/text.c src/util.c src/ipc/json.c $(LDLIBS)
tests/test_hooks: tests/test_hooks.c src/engine/hooks.c src/util.c src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_hooks.c src/engine/hooks.c src/util.c src/ipc/json.c $(LDLIBS)
MEMORY_NEEDS = src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/ux.c src/text.c src/frontmatter.c src/permissions.c src/shellwords.c
tests/test_provider_retry: tests/test_provider_retry.c src/agent/provider_http.c src/agent/model_discovery.c src/agent/codex.c src/agent/http_retry.c \
		src/agent/provider_registry.c src/agent/prompt_cache.c \
		src/agent/compact.c src/agent/usage.c src/agent/json_schema.c src/agent/effort.c src/agent/sysprompt.c src/agent/memory.c src/agent/automem.c src/agent/tasks.c src/agent/tool_schema.c src/agent/tool_search.c \
		src/agent/media.c src/agent/tools.c src/agent/grep.c src/agent/weburl.c src/diffutil.c src/auth.c src/sha256.c src/ipc/json.c src/util.c src/runopts.c src/log.c $(MEMORY_NEEDS)
	$(CC) $(CFLAGS) -o $@ tests/test_provider_retry.c src/agent/provider_http.c src/agent/model_discovery.c src/agent/codex.c src/agent/http_retry.c \
		src/agent/provider_registry.c src/agent/prompt_cache.c \
		src/agent/compact.c src/agent/usage.c src/agent/json_schema.c src/agent/effort.c src/agent/sysprompt.c src/agent/memory.c src/agent/automem.c src/agent/tasks.c src/agent/tool_schema.c src/agent/tool_search.c \
		src/agent/media.c src/agent/tools.c src/agent/grep.c src/agent/weburl.c src/diffutil.c src/auth.c src/sha256.c src/ipc/json.c src/util.c src/runopts.c src/log.c $(MEMORY_NEEDS) $(LDLIBS)
tests/test_memory: tests/test_memory.c src/agent/memory.c src/util.c src/runopts.c src/ipc/json.c $(MEMORY_NEEDS)
	$(CC) $(CFLAGS) -o $@ tests/test_memory.c src/agent/memory.c src/util.c src/runopts.c src/ipc/json.c $(MEMORY_NEEDS) $(LDLIBS)
tests/test_auth: tests/test_auth.c src/auth.c src/sha256.c src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/ux.c src/text.c src/agent/provider_registry.c \
		src/ipc/json.c src/util.c src/runopts.c src/log.c
	$(CC) $(CFLAGS) -o $@ tests/test_auth.c src/auth.c src/sha256.c src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/ux.c src/text.c \
		src/agent/provider_registry.c src/ipc/json.c src/util.c src/runopts.c src/log.c $(LDLIBS)
tests/test_model_discovery: tests/test_model_discovery.c src/agent/model_discovery.c src/agent/codex.c src/agent/effort.c \
		src/agent/provider_registry.c src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/ux.c src/text.c \
		src/auth.c src/sha256.c src/ipc/json.c src/util.c src/runopts.c src/log.c
	$(CC) $(CFLAGS) -o $@ tests/test_model_discovery.c src/agent/model_discovery.c src/agent/codex.c src/agent/effort.c \
		src/agent/provider_registry.c src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/ux.c src/text.c \
		src/auth.c src/sha256.c src/ipc/json.c src/util.c src/runopts.c src/log.c $(LDLIBS)
tests/test_fileindex: tests/test_fileindex.c src/fileindex.c src/mention.c src/util.c
	$(CC) $(CFLAGS) -o $@ tests/test_fileindex.c src/fileindex.c src/mention.c src/util.c $(LDLIBS)
tests/test_storage: tests/test_storage.c $(CORE) src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_storage.c $(CORE) src/ipc/json.c $(LDLIBS)

tests/test_resume: tests/test_resume.c $(CORE) $(RUNTIME) $(IPC) \
                   src/session/manager.c src/session/persisted.c src/session/sidecar.c
	$(CC) $(CFLAGS) -o $@ tests/test_resume.c $(CORE) $(RUNTIME) $(IPC) \
	      src/session/manager.c src/session/persisted.c src/session/sidecar.c $(LDLIBS)

tests/test_tool_search: tests/test_tool_search.c src/agent/tool_search.c src/util.c src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_tool_search.c src/agent/tool_search.c src/util.c src/ipc/json.c $(LDLIBS)
tests/test_contextview: tests/test_contextview.c src/contextview.c src/ux.c src/input.c src/conversation.c src/syntax.c src/text.c src/util.c src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_contextview.c src/contextview.c src/ux.c src/input.c src/conversation.c src/syntax.c src/text.c src/util.c src/ipc/json.c $(LDLIBS)
tests/test_checkpoint: tests/test_checkpoint.c src/agent/checkpoint.c src/diffutil.c src/util.c src/log.c
	$(CC) $(CFLAGS) -o $@ tests/test_checkpoint.c src/agent/checkpoint.c src/diffutil.c src/util.c src/log.c $(LDLIBS)
tests/test_rewind: tests/test_rewind.c $(CORE) $(RUNTIME) $(IPC) \
                   src/session/manager.c src/session/persisted.c src/session/sidecar.c
	$(CC) $(CFLAGS) -o $@ tests/test_rewind.c $(CORE) $(RUNTIME) $(IPC) \
	      src/session/manager.c src/session/persisted.c src/session/sidecar.c $(LDLIBS)

tests/test_runtime_dir: tests/test_runtime_dir.c src/runtime/runtime_dir.c src/log.c src/util.c
	$(CC) $(CFLAGS) -o $@ tests/test_runtime_dir.c src/runtime/runtime_dir.c src/log.c src/util.c $(LDLIBS)
tests/test_registry: tests/test_registry.c $(RUNTIME) src/ipc/json.c src/log.c src/util.c
	$(CC) $(CFLAGS) -o $@ tests/test_registry.c $(RUNTIME) src/ipc/json.c src/log.c src/util.c $(LDLIBS)
tests/test_json: tests/test_json.c src/ipc/json.c src/util.c
	$(CC) $(CFLAGS) -o $@ tests/test_json.c src/ipc/json.c src/util.c $(LDLIBS)
tests/test_framing: tests/test_framing.c src/ipc/framing.c src/ipc/json.c src/log.c src/util.c
	$(CC) $(CFLAGS) -o $@ tests/test_framing.c src/ipc/framing.c src/ipc/json.c src/log.c src/util.c $(LDLIBS)
tests/test_ipc: tests/test_ipc.c $(IPC) src/log.c src/util.c
	$(CC) $(CFLAGS) -o $@ tests/test_ipc.c $(IPC) src/log.c src/util.c $(LDLIBS)
tests/test_sessions: tests/test_sessions.c $(RUNTIME) $(IPC) src/session/manager.c src/session/respawn.c src/session/actions.c src/session/fdxsession.c src/log.c src/util.c src/runopts.c src/config.c src/providers.c src/managed.c src/shellstate.c src/engine/hooks.c src/trust.c src/ux.c src/text.c
	$(CC) $(CFLAGS) -o $@ tests/test_sessions.c $(RUNTIME) $(IPC) src/session/manager.c src/session/respawn.c src/session/actions.c src/session/fdxsession.c src/log.c src/util.c src/runopts.c src/config.c src/providers.c src/managed.c src/shellstate.c src/engine/hooks.c src/trust.c src/ux.c src/text.c $(LDLIBS)
tests/test_spawn: tests/test_spawn.c $(RUNTIME) $(IPC) src/session/manager.c src/log.c src/util.c src/runopts.c src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/ux.c src/text.c $(BIN) $(BIN_SESSION)
	$(CC) $(CFLAGS) -o $@ tests/test_spawn.c $(RUNTIME) $(IPC) src/session/manager.c src/session/actions.c src/log.c src/util.c src/runopts.c src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/ux.c src/text.c $(LDLIBS)
tests/test_headless: tests/test_headless.c src/util.c src/ipc/json.c $(BIN) $(BIN_SESSION)
	$(CC) $(CFLAGS) -o $@ tests/test_headless.c src/util.c src/ipc/json.c $(LDLIBS)
tests/test_recovery: tests/test_recovery.c $(RUNTIME) $(IPC) src/session/manager.c src/session/respawn.c src/session/actions.c src/log.c src/util.c src/runopts.c src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/ux.c src/text.c
	$(CC) $(CFLAGS) -o $@ tests/test_recovery.c $(RUNTIME) $(IPC) src/session/manager.c src/session/respawn.c src/session/actions.c src/log.c src/util.c src/runopts.c src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/ux.c src/text.c $(LDLIBS)
tests/test_security: tests/test_security.c $(RUNTIME) $(IPC) src/session/manager.c src/session/respawn.c src/session/actions.c src/log.c src/util.c src/runopts.c src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/ux.c src/text.c
	$(CC) $(CFLAGS) -o $@ tests/test_security.c $(RUNTIME) $(IPC) src/session/manager.c src/session/respawn.c src/session/actions.c src/log.c src/util.c src/runopts.c src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/ux.c src/text.c $(LDLIBS)
tests/test_stress: tests/test_stress.c $(RUNTIME) $(IPC) src/session/manager.c src/session/respawn.c src/session/actions.c src/log.c src/util.c src/runopts.c src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/ux.c src/text.c
	$(CC) $(CFLAGS) -o $@ tests/test_stress.c $(RUNTIME) $(IPC) src/session/manager.c src/session/respawn.c src/session/actions.c src/log.c src/util.c src/runopts.c src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/ux.c src/text.c $(LDLIBS)

SWEEP_TEST_SRC = $(RUNTIME) $(IPC) src/session/manager.c src/session/sweep.c src/session/actions.c src/session/respawn.c src/tui_client.c src/form.c \
	src/conversation.c src/syntax.c src/input.c src/ux.c src/text.c src/config.c src/providers.c src/managed.c src/engine/hooks.c src/trust.c src/log.c src/util.c src/runopts.c
tests/test_sweep: tests/test_sweep.c src/session/sweep.h $(SWEEP_TEST_SRC)
	$(CC) $(CFLAGS) -o $@ tests/test_sweep.c $(SWEEP_TEST_SRC) $(LDLIBS)

# ---- Phase 3: execution engine tests ----
# The program's own list, so that a new source file is in both.
ENGINE_CORE = $(filter-out src/mention.c src/shellstate.c,$(CORE)) src/ipc/json.c

# The folder of the managed settings is fixed in fdx. The suite has the reader in
# it, and these two programs are fdx with one that looks where the test says.
tests/test_managed: tests/test_managed.c src/managed.h src/plugin_store.c $(ENGINE_CORE)
	$(CC) $(CFLAGS) -o $@ tests/test_managed.c src/plugin_store.c $(filter-out src/managed.c,$(ENGINE_CORE)) $(LDLIBS)
src/managed_test.o: src/managed.c
	$(CC) $(CFLAGS) -DFDX_MANAGED_TEST -c -o $@ $<
tests/managed/fdx: $(OBJ) src/managed_test.o
	mkdir -p tests/managed
	$(CC) $(CFLAGS) -o $@ $(filter-out src/managed.o,$^) $(LDLIBS)
tests/managed/fdx-session: $(SESSION_OBJ) src/managed_test.o
	mkdir -p tests/managed
	$(CC) $(CFLAGS) -o $@ $(filter-out src/managed.o,$^) $(LDLIBS)
managed-test: tests/managed/fdx tests/managed/fdx-session

tests/test_boxnet: tests/test_boxnet.c tests/net_standin.h src/agent/boxnet.h $(ENGINE_CORE)
	$(CC) $(CFLAGS) -o $@ tests/test_boxnet.c $(ENGINE_CORE) $(LDLIBS)
tests/test_sandbox: tests/test_sandbox.c tests/net_standin.h src/agent/sandbox.h src/agent/boxnet.h $(ENGINE_CORE)
	$(CC) $(CFLAGS) -o $@ tests/test_sandbox.c $(ENGINE_CORE) $(LDLIBS)
tests/test_taskboard: tests/test_taskboard.c src/engine/task_board.c src/util.c src/log.c src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_taskboard.c src/engine/task_board.c src/util.c src/log.c src/ipc/json.c $(LDLIBS)
WORKSPACE_SRC = $(sort src/engine/workspace.c src/agent/tools.c src/agent/grep.c src/agent/weburl.c src/diffutil.c src/log.c $(AGENTS_SRC))
tests/test_workspace: tests/test_workspace.c $(WORKSPACE_SRC)
	$(CC) $(CFLAGS) -o $@ tests/test_workspace.c $(WORKSPACE_SRC) $(LDLIBS)
tests/test_toolreg: tests/test_toolreg.c src/engine/toolreg.c src/engine/procmgr.c src/engine/schedule.c src/engine/codeintel.c src/agent/tools.c src/agent/grep.c src/agent/weburl.c src/util.c src/text.c src/diffutil.c src/ipc/json.c src/log.c
	$(CC) $(CFLAGS) -o $@ tests/test_toolreg.c src/engine/toolreg.c src/engine/procmgr.c src/engine/schedule.c src/engine/codeintel.c src/agent/tools.c src/agent/grep.c src/agent/weburl.c src/util.c src/text.c src/diffutil.c src/ipc/json.c src/log.c $(LDLIBS)
tests/test_tools_exec: tests/test_tools_exec.c src/agent/tools.c src/agent/grep.c src/agent/bash.c src/shellwords.c src/agent/weburl.c src/util.c src/text.c src/diffutil.c src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_tools_exec.c src/agent/tools.c src/agent/grep.c src/agent/bash.c src/shellwords.c src/agent/weburl.c src/util.c src/text.c src/diffutil.c src/ipc/json.c $(LDLIBS)
tests/test_media: tests/test_media.c src/agent/media.c src/agent/tools.c src/agent/grep.c src/agent/weburl.c src/util.c src/text.c src/diffutil.c src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_media.c src/agent/media.c src/agent/tools.c src/agent/grep.c src/agent/weburl.c src/util.c src/text.c src/diffutil.c src/ipc/json.c $(LDLIBS)
tests/test_approvals: tests/test_approvals.c $(ENGINE_CORE)
	$(CC) $(CFLAGS) -o $@ tests/test_approvals.c $(ENGINE_CORE) $(LDLIBS)
tests/test_permissions_engine: tests/test_permissions_engine.c $(ENGINE_CORE)
	$(CC) $(CFLAGS) -o $@ tests/test_permissions_engine.c $(ENGINE_CORE) $(LDLIBS)
tests/test_agent_loop: tests/test_agent_loop.c $(ENGINE_CORE)
	$(CC) $(CFLAGS) -o $@ tests/test_agent_loop.c $(ENGINE_CORE) $(LDLIBS)
tests/test_orchestrator: tests/test_orchestrator.c $(ENGINE_CORE)
	$(CC) $(CFLAGS) -o $@ tests/test_orchestrator.c $(ENGINE_CORE) $(LDLIBS)
tests/test_subagents: tests/test_subagents.c $(ENGINE_CORE)
	$(CC) $(CFLAGS) -o $@ tests/test_subagents.c $(ENGINE_CORE) $(LDLIBS)
tests/test_background: tests/test_background.c $(ENGINE_CORE)
	$(CC) $(CFLAGS) -o $@ tests/test_background.c $(ENGINE_CORE) $(LDLIBS)
tests/test_plan_mode: tests/test_plan_mode.c $(ENGINE_CORE)
	$(CC) $(CFLAGS) -o $@ tests/test_plan_mode.c $(ENGINE_CORE) $(LDLIBS)
tests/test_prompt_cache: tests/test_prompt_cache.c src/agent/prompt_cache.c src/agent/usage.c src/providers.c src/agent/json_schema.c src/ipc/json.c src/util.c src/log.c
	$(CC) $(CFLAGS) -o $@ tests/test_prompt_cache.c src/agent/prompt_cache.c src/agent/usage.c src/providers.c src/agent/json_schema.c src/ipc/json.c src/util.c src/log.c $(LDLIBS)
tests/test_tasks: tests/test_tasks.c src/agent/tasks.c src/ux.c src/text.c src/util.c src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_tasks.c src/agent/tasks.c src/ux.c src/text.c src/util.c src/ipc/json.c $(LDLIBS)
tests/test_notebook: tests/test_notebook.c src/notebook.c src/ipc/json.c src/util.c src/log.c
	$(CC) $(CFLAGS) -o $@ tests/test_notebook.c src/notebook.c src/ipc/json.c src/util.c src/log.c $(LDLIBS)
tests/test_goal: tests/test_goal.c src/engine/goal.c src/util.c src/log.c src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_goal.c src/engine/goal.c src/util.c src/log.c src/ipc/json.c $(LDLIBS)
tests/test_classifier: tests/test_classifier.c $(ENGINE_CORE)
	$(CC) $(CFLAGS) -o $@ tests/test_classifier.c $(ENGINE_CORE) $(LDLIBS)
AUTOMEM_SRC = src/agent/automem.c src/config.c src/providers.c src/managed.c src/permissions.c src/shellwords.c src/engine/hooks.c \
	src/trust.c src/ux.c src/text.c src/util.c src/runopts.c src/ipc/json.c
tests/test_automem: tests/test_automem.c $(AUTOMEM_SRC)
	$(CC) $(CFLAGS) -o $@ tests/test_automem.c $(AUTOMEM_SRC) $(LDLIBS)
tests/test_copyblocks: tests/test_copyblocks.c src/copyblocks.c src/util.c
	$(CC) $(CFLAGS) -o $@ tests/test_copyblocks.c src/copyblocks.c src/util.c $(LDLIBS)
tests/test_schedule: tests/test_schedule.c src/engine/schedule.c src/util.c src/log.c src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_schedule.c src/engine/schedule.c src/util.c src/log.c src/ipc/json.c $(LDLIBS)
tests/test_plugins: tests/test_plugins.c $(AGENTS_SRC)
	$(CC) $(CFLAGS) -o $@ tests/test_plugins.c $(AGENTS_SRC) $(LDLIBS)
tests/test_agents: tests/test_agents.c $(AGENTS_SRC)
	$(CC) $(CFLAGS) -o $@ tests/test_agents.c $(AGENTS_SRC) $(LDLIBS)
tests/test_cli: tests/test_cli.c src/cli.c $(AGENTS_SRC) src/agent/json_schema.c src/conversation.c src/syntax.c
	$(CC) $(CFLAGS) -o $@ tests/test_cli.c src/cli.c $(AGENTS_SRC) src/agent/json_schema.c src/conversation.c src/syntax.c $(LDLIBS)
tests/test_effort: tests/test_effort.c src/agent/effort.c src/providers.c src/util.c src/runopts.c src/ipc/json.c
	$(CC) $(CFLAGS) -o $@ tests/test_effort.c src/agent/effort.c src/providers.c src/util.c src/runopts.c src/ipc/json.c $(LDLIBS)

tests/test_trust: tests/test_trust.c src/trust.c src/ipc/json.c src/util.c src/log.c
	$(CC) $(CFLAGS) -o $@ tests/test_trust.c src/trust.c src/ipc/json.c src/util.c src/log.c $(LDLIBS)
tests/test_worktree: tests/test_worktree.c src/worktree.c src/trust.c src/ipc/json.c src/util.c src/log.c
	$(CC) $(CFLAGS) -o $@ tests/test_worktree.c src/worktree.c src/trust.c src/ipc/json.c src/util.c src/log.c $(LDLIBS)
IPC_NOJSON = $(filter-out src/ipc/json.c,$(IPC))
ENGINE_IPC_SRC = $(RUNTIME) $(IPC_NOJSON) src/session/manager.c src/session/respawn.c src/tui_client.c src/form.c \
	$(filter-out src/session/session_main.c,$(SESSION_SRC)) src/shellstate.c $(ENGINE_CORE)
tests/test_engine_ipc: tests/test_engine_ipc.c src/session/session.h $(ENGINE_IPC_SRC)
	$(CC) $(CFLAGS) -o $@ tests/test_engine_ipc.c $(ENGINE_IPC_SRC) $(LDLIBS)
tests/test_persist: tests/test_persist.c $(RUNTIME) $(IPC_NOJSON) src/session/manager.c $(ENGINE_CORE)
	$(CC) $(CFLAGS) -o $@ tests/test_persist.c $(RUNTIME) $(IPC_NOJSON) src/session/manager.c $(ENGINE_CORE) $(LDLIBS)
tests/test_recovery2: tests/test_recovery2.c $(RUNTIME) $(IPC_NOJSON) src/session/manager.c $(ENGINE_CORE)
	$(CC) $(CFLAGS) -o $@ tests/test_recovery2.c $(RUNTIME) $(IPC_NOJSON) src/session/manager.c $(ENGINE_CORE) $(LDLIBS)

# ---- headless PTY smoke test ----
SMOKE = tests/pty_smoke.py \
	tests/pty_panels.py \
        tests/pty_shell_mode.py \
        tests/pty_file_picker.py \
        tests/pty_exit_semantics.py \
        tests/pty_signal_restore.py \
        tests/pty_title.py \
        tests/pty_suspend.py \
        tests/pty_theme_hot_reload.py \
        tests/pty_daily_use.py \
        tests/hooks_events.py \
        tests/pty_hub_typing.py \
        tests/pty_start.py \
        tests/pty_keys.py \
        tests/pty_queue.py \
        tests/pty_command_line.py \
        tests/pty_resume_anywhere.py \
        tests/pty_past_conversations.py \
        tests/pty_branch_fork.py \
        tests/pty_new_conversation.py \
        tests/pty_rewind.py \
        tests/pty_context.py \
        tests/pty_goal.py \
        tests/pty_screen_settings.py \
        tests/pty_auto_mode.py \
        tests/pty_output_style.py \
        tests/pty_mcp_json.py \
        tests/pty_thinking.py \
        tests/pty_tasks.py \
        tests/pty_skills.py \
        tests/pty_bundled_skills.py \
        tests/pty_schedule.py \
        tests/pty_automem.py \
        tests/pty_status_usage.py \
        tests/test_print_run.py \
        tests/test_tool_search.py \
        tests/test_webtools.py \
        tests/test_run_options.py \
        tests/test_own_agents.py \
        tests/test_skill_scope.py \
        tests/test_agent_messages.py \
        tests/test_output_styles.py \
        tests/test_unknown_project.py \
        tests/test_plugin_parts.py \
        tests/test_plugin_store.py \
        tests/pty_plugins.py
# one after another; `make -j3 -k -Otarget smoke` runs them side by side and goes on after a failure
smoke: $(SMOKE:%=run-%)
$(SMOKE:%=run-%): run-%: $(BIN) $(BIN_SESSION)
	python3 $*

# mock Anthropic Messages API: SSE sequence, tool blocks, validation; and the
# permission modes of `fdx -p` and what a resume keeps of a compaction, with a
# stand-in model
mock-check: $(BIN) $(BIN_SESSION) managed-test
	python3 tests/test_mock_api.py
	python3 tests/test_print_mode.py
	python3 tests/test_thinking.py
	python3 tests/test_documented_settings.py
	python3 tests/test_providers.py
	python3 tests/test_sandbox_run.py
	python3 tests/test_managed_run.py
	python3 tests/test_resume_compacted.py
	python3 tests/test_codex_oauth_e2e.py
	python3 tests/test_chatgpt_login.py
	python3 tests/test_chatgpt_wire.py

# install.sh and `fdx update` against a stand-in for the release page: no network
install-check: $(BIN)
	sh tests/install_check.sh
	sh tests/update_check.sh

# documentation counts: suite and visual-screen numbers match the harness
docs-check:
	python3 tools/check_counts.py

# visual regression: capture golden frames (default) or verify against them
visual: $(BIN) $(BIN_SESSION)
	python3 tests/visual_capture.py
visual-check: $(BIN) $(BIN_SESSION)
	python3 tests/visual_capture.py --check

# ---- PRD milestone demos ----
milestone: $(BIN) $(BIN_SESSION)
	FDX_SESSION_BIN=$(CURDIR)/fdx-session bash tests/milestone_demo.sh

# Phase 3: execution engine milestone demo (PRD section 21)
milestone3: $(BIN) $(BIN_SESSION)
	FDX_SESSION_BIN=$(CURDIR)/fdx-session bash tests/milestone3_demo.sh

clean:
	rm -f $(OBJ) $(DEP) $(SESSION_OBJ) $(BIN) $(BIN_SESSION) $(TESTS)
	rm -f src/managed_test.o src/managed_test.d tests/managed/fdx tests/managed/fdx-session
	rm -f tests/*.o tests/*.d

.PHONY: managed-test $(SMOKE:%=run-%) all test tests smoke milestone clean mock-check docs-check install-check asan fuzz
-include $(DEP)

shell-check: ## PTY regression: Ctrl+L during a running ! shell must not crash
	python3 tests/pty_shell_bg.py

# ---- sanitizer run (opt-in; rebuilds the tree, so `make clean` after) ----
# -fno-sanitize-recover: without it UBSan only prints and the suite still passes.
ASAN_FLAGS = -O1 -g -fsanitize=address,undefined,float-cast-overflow \
	-fno-sanitize-recover=all -fno-omit-frame-pointer
# some suites keep fixtures alive on purpose; enable leak checks with ASAN_LEAKS=1
ASAN_LEAKS ?= 0
ASAN_LOGS  ?= /tmp/asan-tests
ASAN_OBJ   = bin/asan
asan:
	$(MAKE) clean
	rm -f $(ASAN_OBJ)/*.o $(ASAN_OBJ)/*.d
	CC_ONCE_CC="$(CC)" CC_ONCE_DIR=$(ASAN_OBJ) \
	    $(MAKE) CC=tools/cc-once.sh SAN="$(ASAN_FLAGS)" $(TESTS)
	@mkdir -p $(ASAN_LOGS); fail=0; for t in $(TESTS); do \
	    log=$(ASAN_LOGS)/$$(basename $$t).log; \
	    ASAN_OPTIONS=detect_leaks=$(ASAN_LEAKS) UBSAN_OPTIONS=print_stacktrace=1 \
	        ./$$t >$$log 2>&1 || { echo "ASAN FAIL $$t, exit code $$? ($$log)"; tail -n 40 $$log; fail=1; }; done; \
	[ $$fail = 0 ] && echo "ASAN/UBSAN CLEAN ($(words $(TESTS)) suites)"; exit $$fail

# ---- fuzz runs of what reads text from outside (docs/TESTING.md) ----
# The same random seed gives the same inputs: FUZZ_SEED=2 tries others.
FUZZ_SECONDS ?= 20
FUZZ_SEED    ?= 1
FUZZ_FMT  = src/ipc/json.c src/util.c src/runopts.c src/log.c
FUZZ_CONF = src/config.c src/providers.c src/managed.c src/trust.c src/engine/hooks.c src/ux.c src/text.c src/permissions.c src/shellwords.c
FUZZ_HTTP = src/agent/http_retry.c src/agent/model_discovery.c src/agent/codex.c src/agent/provider_registry.c src/agent/prompt_cache.c src/agent/compact.c src/agent/usage.c src/agent/json_schema.c src/agent/effort.c \
	src/agent/sysprompt.c src/agent/memory.c src/agent/automem.c src/agent/tasks.c src/agent/tool_schema.c src/agent/tool_search.c src/agent/media.c src/agent/tools.c src/agent/grep.c src/agent/weburl.c src/diffutil.c src/auth.c src/sha256.c
FUZZ = json sse ipc mcp config keys shell yaml

fuzz_src_json   = $(FUZZ_FMT)
fuzz_src_sse    = $(FUZZ_FMT) $(FUZZ_HTTP) $(MEMORY_NEEDS)
fuzz_src_ipc    = $(FUZZ_FMT) src/ipc/framing.c src/ipc/protocol.c
fuzz_src_mcp    = $(MCP_NEEDS)
fuzz_src_config = $(FUZZ_FMT) $(FUZZ_CONF)
fuzz_src_shell  = $(FUZZ_FMT) $(FUZZ_CONF)
fuzz_src_yaml   = $(FUZZ_FMT) src/yaml.c
fuzz_src_keys   = src/input.c src/text.c src/util.c

fuzz:
	@mkdir -p bin/fuzz
	rm -f bin/fuzz/*.o bin/fuzz/*.d
	$(foreach f,$(FUZZ),CC_ONCE_CC="$(CC)" CC_ONCE_DIR=bin/fuzz tools/cc-once.sh $(CFLAGS) $(ASAN_FLAGS) \
	    -o bin/fuzz/fuzz_$(f) tests/fuzz/fuzz_$(f).c $(fuzz_src_$(f)) $(LDLIBS) &&) true
	$(foreach f,$(FUZZ),bin/fuzz/fuzz_$(f) -t $(FUZZ_SECONDS) -s $(FUZZ_SEED) tests/fuzz/seeds/$(f)/* &&) true


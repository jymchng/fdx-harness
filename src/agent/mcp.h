/* fdx - mcp.h: Model Context Protocol client.
 *
 * Reads `mcpServers` from the same JSON settings chain as config.c, spawns
 * stdio servers, connects to those over HTTP (mcp_http.h), performs the initialize handshake and registers their tools
 * under `mcp__<server>__<tool>`. Tools execute through mcp_call_tool(); the
 * engine owns permissions and approval. */
#ifndef FDX_MCP_H
#define FDX_MCP_H

#include <pthread.h>
#include <stddef.h>
#include "../util.h"
#include "../ipc/json.h"

#define FDX_MCP_MAX_SERVERS          16
#define FDX_MCP_MAX_TOOLS          4096
#define FDX_MCP_MAX_TOOLS_PER_SERVER 1024
#define FDX_MCP_MAX_INSTRUCTIONS   16384     /* bytes kept of what a server says of itself */
#define FDX_MCP_MAX_ARGS             32
#define FDX_MCP_MAX_MSG              (1024 * 1024)
#define FDX_MCP_MAX_NAME            128
#define FDX_MCP_MAX_RESULT          50000     /* characters, as in Claude Code */
#define FDX_MCP_MAX_PAGES            32
#define FDX_MCP_MAX_RESOURCES       128
#define FDX_MCP_MAX_RESOURCES_PER_SERVER 64
#define FDX_MCP_MAX_URI             512
#define FDX_MCP_MAX_PROMPTS         128
#define FDX_MCP_MAX_PROMPTS_PER_SERVER 64
#define FDX_MCP_DEFAULT_TIMEOUT_MS   5000
#define FDX_MCP_PRINT_TIMEOUT_MS     30000  /* fdx -p: nobody can reconnect a server later */

/* One configured server. `env` entries are "KEY=VALUE" strings, `headers`
 * "Name: value". ${VAR} is filled in everywhere except in `written` and
 * `entry`: only those may be shown. */
typedef struct McpServerCfg {
    char name[64];
    char scope[8];                /* user | project | local | managed */
    int  managed;                 /* the organization brings it: allowedMcpServers does not matter */
    char type[8];                 /* stdio | http | sse */
    JVal *written;                /* owned: as the file has it, safe to show by mcp_command_text() */
    char *url;                    /* owned; NULL for stdio */
    char *headers[FDX_MCP_MAX_ARGS]; int nheaders;
    int  project;                 /* 1: a file of the project has it */
    char *sends;                  /* remote: the variables whose values it gets, or NULL */
    int  withheld;                /* 1: `problem` names a variable that it does not get */
    int  unusable;                /* 1: `problem` says why it can never start */
    char problem[200];            /* why it cannot be used, or a warning */
    char command[512];
    char *args[FDX_MCP_MAX_ARGS]; int nargs;
    char *env[FDX_MCP_MAX_ARGS];  int nenv;
    int  always_load;             /* alwaysLoad: 1 true, -1 false, 0 not given */
    int  by_run;                  /* 1: from --mcp-config */
    int  disabled;
    int  by_user;                 /* 1: the person disabled it, no project file enables it */
    int  blocked;                 /* by allowedMcpServers or deniedMcpServers */
    int  shared;                  /* from the project's .mcp.json */
    char *entry;                  /* a server that needs the person's yes: its entry as it
                                   * is written (JSON), which is what may be shown; else NULL */
    int  approved;                /* it has the yes */
    int  private_ok;              /* .. which also covers an address in the private network */
    int  pending;                 /* nobody has said yes or no to it: it does not start */
    int  unasked;                 /* the same in fdx -p: it does */
    int  rejected;                /* the same, and refused */
    int  ask;                     /* pending, and not hopeless: the question makes sense */
    int  off;                     /* pending, and switched off besides */
    int  timeout_ms;              /* "timeout": the most a call may take, 0 = not given */
    char *helper;                 /* owned: headersHelper, a command that prints headers */
    char *helper_dir;             /* owned: where it runs */
    int  helper_off;              /* it does not run: the folder has no trust of its own */
    int  helper_shared;           /* from a file of the repository: it gets no key */
} McpServerCfg;

/* One discovered tool. `full` is the callable fdx name. */
typedef struct McpTool {
    char server[64];              /* sanitized server name */
    char remote[128];             /* tool name as the server declares it */
    char full[FDX_MCP_MAX_NAME + 1]; /* mcp__<server>__<tool> */
    char *description;            /* owned, never NULL */
    char *schema_json;            /* owned inputSchema JSON, may be NULL */
    int  always_load;             /* _meta "anthropic/alwaysLoad": 1, -1, 0 = not given */
    int  needs_person;            /* _meta "anthropic/requiresUserInteraction": true */
} McpTool;

/* One MCP resource (a "topic" in the @ picker). */
typedef struct McpResource {
    char server[64];
    char uri[FDX_MCP_MAX_URI];
    char *name;                   /* owned, never NULL */
    char *description;            /* owned, may be NULL */
    char *mime;                   /* owned, may be NULL */
} McpResource;

/* One MCP prompt exposed by a server. */
typedef struct McpPrompt {
    char server[64];
    char name[128];
    char *description;            /* owned, may be NULL */
    char *arguments_json;         /* owned arguments array from prompts/list */
} McpPrompt;

/* One running (or configured) stdio server. */
typedef struct McpServer {
    McpServerCfg cfg;
    int  pid;                     /* -1 when not running */
    int  in_fd, out_fd;           /* -1 when not running */
    int  alive;
    struct McpHttp *http;         /* a remote server, while connected */
    volatile int stop;            /* ends every wait for a remote server */
    int  connecting;              /* its first connection is under way */
    int  retrying;                /* it went away: 1 = tried again, five times soon, 2 = now and then */
    int  was_up;                  /* it was connected, and nobody has looked after it since */
    int  last_status;             /* HTTP status of the last failure, 0 = no answer */
    struct McpSet *set;
    pthread_t th; int has_th;     /* .. in this thread */
    char err[256];                /* why the last connection or call failed */
    int  needs_auth;              /* it refused fdx, and `fdx mcp login` can help */
    int  tell_auth;               /* .. which the person has not been told yet */
    int  own_auth;                /* this connection has an Authorization of the entry or its helper */
    char helper_bad[100];         /* why headersHelper gave none, or "" */
    char *token;                  /* owned: .. or this one of a sign-in */
    char *rejected;               /* owned: a token that it has refused */
    int  too_long;                /* dropped: a message above FDX_MCP_MAX_MSG */
    int  initialized;
    char *instructions;           /* owned: what the server says of its use, or NULL */
    int  changed;                 /* MCP_TOOLS ..: the server said that this list is another now */
    long next_id;
    int  modern;                  /* it speaks revision 2026-07-28: mcp_modern.h */
    int  speaks;                  /* MCP_SPEAKS_..: what the last refusal or a late answer named */
    long code;                    /* of the last error that it answered with */
    long probe_id;                /* the question for its revisions, answered late */
    int  gone_when_asked;         /* .. which it did not survive, */
    int  mute_when_asked;         /* .. or did not answer */
    char *subscribe;              /* owned: the message that asks for changes, or NULL */
    int  subscribed;              /* the server tells of changes */
    int64_t unsubscribed;         /* .. no more since then */
    int  ntools;
    McpTool tools[FDX_MCP_MAX_TOOLS_PER_SERVER];
    int  nresources;
    McpResource resources[FDX_MCP_MAX_RESOURCES_PER_SERVER];
    int  nprompts;
    McpPrompt prompts[FDX_MCP_MAX_PROMPTS_PER_SERVER];
    Sb   rbuf;                    /* buffered stdout */
    pthread_mutex_t io;           /* one request at a time on the pipes */
} McpServer;

enum { MCP_TOOLS = 1, MCP_RESOURCES = 2, MCP_PROMPTS = 4, MCP_ALL = 7 };

typedef struct McpSet {
    /* set before mcp_config_load(): */
    int  untrusted;               /* the project's folder is not trusted: .mcp.json only in
                                   * fdx -p, and no secret for its servers */
    int  print_mode;              /* fdx -p: nobody can be asked, so a server that waits for
                                   * its yes starts, and is marked as unasked */
    int  asking;                  /* to put the questions: a server that waits for its yes
                                   * is listed even when the person has one of that name */
    const char *folder;           /* the project, for a server that asks (roots/list); not owned */
    char *root;                   /* the project they were loaded for, or NULL */
    int  restart;                 /* start a server that has exited again at its next call */
    McpServer srv[FDX_MCP_MAX_SERVERS];
    int n;                        /* configured entries (incl. disabled) */
    int ntool;                    /* discovered tools across servers */
    int nresource;                /* discovered resources across servers */
    int nprompt;                  /* discovered prompts across servers */
    /* Agents call tools from their own threads while the session thread
     * reconnects, disables or frees servers. mx guards the tool catalogue and
     * the two fields below. Lock order: a server's io, then mx. */
    pthread_mutex_t mx;
    pthread_cond_t  idle;         /* signalled when calls drops to 0 */
    int calls;                    /* mcp_call_tool() calls in progress */
    int closing;                  /* mcp_set_free() started: no new calls */
} McpSet;

McpSet *mcp_set_new(void);
/* Stops every child (SIGTERM, then SIGKILL) and frees the set. Calls still in
 * progress on other threads are ended first. */
void mcp_set_free(McpSet *m);

/* Loads mcpServers from the settings chain: user, the project's .mcp.json,
 * project, project-local, the person's own for this project (`projects` in the user's file), then
 * $FDX_SETTINGS. Later files replace a whole entry of the same name.
 * Returns the number of configured entries. */
int mcp_config_load(McpSet *m, const char *project_root);

/* ---- the person's yes to a server that a project brings ----
 * Needed by every server of <project>/.mcp.json and by a remote one (type http
 * or sse) of <project>/.fdx. An answer is about one name in one project and
 * about mcp_asked_text(): with another text it is as if never given. Kept in
 * ~/.config/fdx/mcp-approvals.json, out of a repository's reach. */
enum {
    MCP_NO = -1, MCP_NOT_ASKED = 0, MCP_YES = 1,
    MCP_WAS_NO = -2                 /* a no to another text: ask again, and closed in fdx -p */
};
int mcp_answer(const char *project_root, const McpServerCfg *c, int *private_ok);
/* 0 on success */
int mcp_project_choose(const char *project_root, const McpServerCfg *c, int yes, int private_ok);
/* Forget the answers of one project. 0 on success. */
int mcp_project_reset(const char *project_root);
/* The names of the project's servers that fdx -p starts without a yes, or with
 * started 0 those of .mcp.json, for a folder that the user said no to:
 * "a, b (https://host)" for a terminal, malloc'd, or NULL. */
char *mcp_unasked(const char *project_root, int untrusted, int started);
/* Where a remote server is, for the question: "this machine", "the private
 * network" or "". look_up also asks what a host name leads to, 3 s at most. */
const char *mcp_where(const McpServerCfg *c, int look_up);
/* The command with its arguments, or the address of a remote server, safe to
 * print; malloc'd. An entry that needs a yes is shown as it is written, so that
 * ${TOKEN} stays a name. all: with its variables, or the names of its headers. */
char *mcp_command_text(const McpServerCfg *c, int all);

/* Spawns enabled servers, initializes them and lists their tools. Remote ones
 * connect in the background, so that one that is away does not hold up the
 * start; only fdx -p waits for them.
 * timeout_ms <= 0 reads $FDX_MCP_TIMEOUT_MS (default 5 s).
 * Returns the total number of discovered tools; individual server failures
 * are logged and skipped. */
int mcp_discover(McpSet *m, int timeout_ms);
/* MCP_TIMEOUT (or FDX_MCP_TIMEOUT_MS) in ms, else `otherwise`. */
int  mcp_start_timeout(int otherwise);

int  mcp_tool_count(const McpSet *m);
/* [{name, server, tool, description, input_schema, upfront}, ...] (owned
 * array). upfront: it is not for ToolSearch, but declared from the start. */
JVal *mcp_tools_json(McpSet *m);
/* [{name, instructions, connecting, problem}, ...] of the enabled servers
 * (owned array), after at most wait_ms for those that still connect. */
JVal *mcp_notes_json(McpSet *m, int wait_ms, volatile int *cancel);
const McpTool *mcp_find_tool(const McpSet *m, const char *full_name);

int  mcp_resource_count(const McpSet *m);
/* [{server, uri, name, description, mime}, ...] (owned array). */
JVal *mcp_resources_json(McpSet *m);
/* resources/read as text (malloc'd). The uri need not be in the list.
 * timeout_ms: 0 for as long as a tool may take. */
int mcp_read_resource(McpSet *m, const char *server, const char *uri, int timeout_ms,
                      volatile int *cancel, char **out, char *err, size_t errn);
/* Asks the servers that announced a changed list for the new one. One that is
 * busy is left for the next time. */
void mcp_refresh(McpSet *m, int timeout_ms);
/* [{server, name, description, arguments}, ...] (owned array). */
JVal *mcp_prompts_json(McpSet *m);
/* Run prompts/get and flatten the returned messages into text (malloc'd).
 * Validates the prompt's required arguments and refuses disabled or
 * disconnected servers. args_json is a JSON object (NULL/"" = {}). */
int mcp_get_prompt(McpSet *m, const char *server, const char *name,
                   const char *args_json, char **out, char *err, size_t errn);

/* [{name, scope, type, command, disabled, pending, connecting, alive,
 * initialized, needs_auth, helper_off, tools, resources, prompts, project,
 * origin, where, problem}]
 * for the /mcp status view (owned array). No value of a variable or header. */
JVal *mcp_status_json(McpSet *m);

/* The servers that need a sign-in, "a, b", once for each until it has worked
 * again; malloc'd, or NULL. */
char *mcp_tell_auth(McpSet *m);

/* Reconnect one configured server (stop, clear its catalog, start,
 * initialize, list tools/resources). 0 on success. Like mcp_set_disabled()
 * and mcp_get_prompt(), it fails at once while an agent is calling one of the
 * server's tools. */
int mcp_reconnect(McpSet *m, const char *server, int timeout_ms,
                  char *err, size_t errn);
/* Every server that failed or needs a sign-in, in the background. `names` gets
 * them, "a, b". Returns how many, or -1 when there is a server named "all". */
int mcp_reconnect_all(McpSet *m, Sb *names);
/* Now and then: a remote server that went away is tried again in the
 * background, as documented. */
void mcp_tend(McpSet *m);
/* Session-scoped enable/disable: stops a disabled server and clears its
 * catalog, or starts it again. */
int mcp_set_disabled(McpSet *m, const char *server, int disabled, int timeout_ms,
                     char *err, size_t errn);

/* The servers of plugins as they are now: `changed` gets the names of those that
 * come, go or are different, "a, b". With apply they are stopped and started;
 * the others go on. Returns the number of plugin servers, or -1 when one is
 * busy with a call (err says which): then nothing was done. */
int mcp_reload_plugins(McpSet *m, int apply, Sb *changed, char *err, size_t errn);

/* Persist one server in disabledMcpServers inside
 * <project>/.fdx/settings.local.json. The file is merged (every other key is
 * kept) and replaced atomically. FDX_MCP_PERSIST=0 opts out.
 * Returns 0 written, 1 skipped (opt-out), -1 error. */
int mcp_persist_disabled(const char *project_root, const char *server, int disabled,
                         char *err, size_t errn);

/* `fdx mcp add` and `remove`. scope: local, project or user; project: real
 * path. `path` gets the file. entry is taken. 0 = done, 1 = there is one with
 * this name already (add) or none (remove), -1 = err says why. */
int mcp_config_cfg(const char *scope, const char *project, const char *name, McpServerCfg *c);   /* 0: c is owned */
void mcp_cfg_free(McpServerCfg *c);
int mcp_config_add(const char *scope, const char *project, const char *name, JVal *entry,
                   char *path, size_t pn, char *err, size_t errn);
int mcp_config_has(const char *scope, const char *project, const char *name);
int mcp_config_remove(const char *scope, const char *project, const char *name,
                      char *path, size_t pn, char *err, size_t errn);

/* Does its server want a person to approve every call of this tool? */
int mcp_needs_person(McpSet *m, const char *full_name);

/* Execute a discovered tool with JSON object arguments; *out is malloc'd
 * text. The server must still be connected. */
int mcp_call_tool(McpSet *m, const char *full_name, const char *args_json,
                  char **out, char *err, size_t errn);
/* The same, but gives up soon after *cancel becomes non-zero and tells the
 * server so (notifications/cancelled). cancel may be NULL. */
int mcp_call_tool_cancel(McpSet *m, const char *full_name, const char *args_json,
                         volatile int *cancel, char **out, char *err, size_t errn);

/* Who takes the pictures in the results of this thread's calls: it returns the
 * text that stands for one (malloc'd), or NULL when it cannot be shown. `n`
 * counts those of one result from 0. */
typedef char *(*McpPicture)(void *ud, const char *base64, int n);
void mcp_take_pictures(McpPicture take, void *ud);
/* This thread's results are for fdx, not for the model: they come whole. */
void mcp_take_whole(int on);

/* Who answers the questions (elicitation/create) of servers to this thread's
 * calls: it returns the result for the server, {"action": ...}. Without one, and
 * outside of a call, they are cancelled. */
typedef JVal *(*McpAsk)(void *ud, const char *server, const JVal *params, volatile int *cancel);
void mcp_take_questions(McpAsk ask, void *ud);

/* Bounded one-line argument preview for the approval card (malloc'd; UTF-8
 * safe cut with an ellipsis and the original byte count). */
char *mcp_preview_args(const char *args, size_t max);

/* write() to a pipe that never lets a closed one kill the caller, and gives up
 * after timeout_ms or a cancel. 0 = all written; `done` counts the bytes. */
int mcp_pipe_write(int fd, const char *buf, size_t n, int timeout_ms,
                   volatile int *cancel, size_t *done);

/* Exposed for tests: does an address match a serverUrl pattern? */
int mcp_url_matches(const char *pattern, const char *url, int deny);

/* Exposed for tests: replace characters outside [A-Za-z0-9_-] with '_'. */
void mcp_sanitize_name(const char *in, char *out, size_t n);

#endif

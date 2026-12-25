/* fdx - codex.h: the Responses API, in which a ChatGPT subscription is asked.
 *
 * The conversation is kept in the form of chat completions, and each request is
 * written anew from it. What the service wants was measured for OnlyBash:
 * store:false, stream:true and flat function tools. */
#ifndef FDX_CODEX_H
#define FDX_CODEX_H

#include "../ipc/json.h"

#define CODEX_BASE_URL "https://chatgpt.com/backend-api/codex"

/* Asked when no model is chosen and the list of the plan cannot be read. */
#define CODEX_GUESS "gpt-5-codex"

/* A chat completions request as a Responses one, owned. cache_key: one for the
 * conversation, NULL or "" for none. */
JVal *codex_request(const JVal *chat, const char *cache_key);

/* The models of the account's list {"models": [{slug, visibility, priority}]}:
 * those to be shown, the lowest priority first. An array of ids, owned; NULL
 * when `root` is no such list. Keeps how much each takes. */
JVal *codex_models(const JVal *root, const char *base);

/* Whether the list of the address below which `url` is came not long ago;
 * then with its first model (malloc'd). */
int codex_known(const char *url, char **first);

/* How many tokens such a model takes, as the last list said; 0 = unknown. */
long codex_window(const char *model);

/* " The limit ends at 17:30 (in 2 h 5 min)." when the error says so, else "" */
void codex_limit_ends(const JVal *error, char *out, size_t n);

/* What an answer says that is an error (the message of any of the known forms,
 * else the beginning of it); malloc'd, without `token`. NULL: `body` is empty. */
char *codex_said(const char *body, const char *token);

/* What to say of an answer that is no JSON: the title of a web page, else the
 * beginning of the text. malloc'd. */
char *codex_page(const char *body);

/* Blots out the token where somebody sent it back. */
void codex_hide(char *text, const char *token);

/* What a refusal means for the person ("" = the message says enough). */
void codex_refusal(int status, const char *model, const char *code, const char *said, char *out, size_t n);

/* An error in the middle of the answer: a failure of theirs that may pass? */
int codex_passes(const char *said);

#endif

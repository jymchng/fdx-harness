/* fdx - providers.h: the model providers, built in or of the settings.
 *
 * Each is an entry under "providers" in a settings file, with OnlyBash's names
 * (docs/ux/custom-providers.md); the built-in ones are the lowest layer. The
 * layers merge field by field into a set that never changes and is never
 * freed, so a copy of a Config can point at it. */
#ifndef FDX_PROVIDERS_H
#define FDX_PROVIDERS_H

#include <stddef.h>
#include "config.h"
#include "ipc/json.h"

typedef enum { PROV_AUTH_KEY = 0, PROV_AUTH_OPTIONAL, PROV_AUTH_NONE, PROV_AUTH_CHATGPT } ProviderAuth;

/* Texts are "" and lists NULL when they are not given. */
typedef struct ProviderDef {
    const char *id, *title;
    const char *api;                        /* openai, anthropic, codex, mock; "": by the model */
    const char *base_url, *api_key, *api_key_helper, *auth_header;
    const char *model;                      /* its default */
    const char *start;                      /* the command that starts a local server */
    const char *prompt_cache;               /* auto, cache_control, key, off */
    ProviderAuth auth;
    int discover, local, hidden, disabled;
    int own_url;                            /* base_url is of a settings file, not the built-in one */
    int own;                                /* some settings file says something about it */
    const JVal *api_key_env, *models, *aliases;     /* of texts */
    const JVal *headers, *pricing, *reasoning;      /* objects */
} ProviderDef;

/* `under` (NULL: the built-in ones) with a file's "providers" on top. narrow: a
 * project's file, which sets nothing about addresses and keys and defines
 * nothing; *held gets the names of what is left out for that, "" = none. What is
 * wrong is said on stderr, once in a process. */
const ProviderSet *provider_set_merge(const ProviderSet *under, const JVal *providers, int narrow, const char **held);

/* By name or alias, NULL when there is none or it is disabled. "google" and
 * "codex", fdx's names of old, are aliases of gemini and chatgpt. */
const ProviderDef *provider_def(const Config *c, const char *name);
/* The name for `name`: 1 = there is such a provider, 0 = out is `name`, tidied */
int provider_canonical(const Config *c, const char *name, char *out, size_t n);
/* The visible ones by name: the i-th, NULL behind the last. */
const ProviderDef *provider_visible(const Config *c, size_t i);
/* The one place that reads "NAME/MODEL": the provider when NAME is one, by any
 * of its names ("codex/x" and "chatgpt/x"), with *model behind the slash; else
 * NULL, and the whole is the name of a model. */
const ProviderDef *provider_of_model(const Config *c, const char *spec, const char **model);
int provider_key_required(const ProviderDef *d);
/* Does a provider take its key from the variable `name`? */
int provider_key_env(const Config *c, const char *name);

/* Where requests to it go: "" when that is not known. */
const char *provider_base(const Config *c, const ProviderDef *d);

/* {"providers": {...}} of the built-in ones, for the caller to free */
JVal *provider_built_in(void);

/* What is wrong with values under "providers" (a file's own object), a line each:
 * "providers.gw.api: \"x\" is not valid (want ...)". NULL = nothing. */
char *provider_check(const JVal *providers);

#endif

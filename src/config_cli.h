/* fdx - config_cli.h: `fdx config ...`, with OnlyBash's words and options. */
#ifndef FDX_CONFIG_CLI_H
#define FDX_CONFIG_CLI_H

#include <stdio.h>
#include "config.h"

/* argv[0] is "config". 0 = done, 1 = it failed, 2 = not a command. */
int config_cli(int argc, char **argv);
/* The settings that count in this folder, for the caller to free. */
Config *config_cli_load(void);
/* One value in the user's settings, as `fdx config set KEY VALUE`. 0 = written. */
int config_user_set(const char *key, const char *value);
void config_cli_help(FILE *out);

#endif

/* fdx - yaml.h: a value of a YAML file as JSON.
 *
 * What the `hooks:` of a skill or an agent file is written in: maps and lists
 * by indentation or in { } and [ ], quoted and plain text, | and > blocks,
 * comments. Anchors, tags and several documents are an error, not a guess. */
#ifndef FDX_YAML_H
#define FDX_YAML_H

#include "ipc/json.h"

/* NULL with a reason in err when it is not understood completely. */
JVal *yaml_read(const char *text, size_t len, char *err, size_t errn);

#endif

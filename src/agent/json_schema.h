/* fdx - json_schema.h: checks a value against a JSON Schema (--json-schema).
 *
 * The keywords that say what a value may be: type, enum, const, properties,
 * required, additionalProperties, minProperties, maxProperties, items,
 * minItems, maxItems, uniqueItems, minLength, maxLength, minimum, maximum,
 * exclusiveMinimum, exclusiveMaximum, multipleOf, allOf, anyOf, oneOf, not and
 * $ref to a place in the same document. `format` is an annotation. */
#ifndef FDX_JSON_SCHEMA_H
#define FDX_JSON_SCHEMA_H

#include <stddef.h>
#include "../ipc/json.h"

/* 0, or -1 with what is wrong with the schema itself. A keyword that would
 * restrict a value and that fdx does not check is an error too. */
int json_schema_valid(const JVal *schema, char *err, size_t errn);
/* 0, or -1 with the first place in `v` that does not fit, for the model. */
int json_schema_check(const JVal *schema, const JVal *v, char *err, size_t errn);

#endif

/*
 * json.h - NotZilla 98: tiny read-only JSON navigator (portable C99)
 *
 * Works directly on a bounded text buffer: no tree is built, values are
 * located by skipping. Every function takes the buffer end and never reads
 * past it, so truncated or hostile JSON just yields "not found".
 */
#ifndef SB_JSON_H
#define SB_JSON_H

#include <stddef.h>

const char *js_ws(const char *p, const char *e);
/* p at a value: returns pointer just past it, or NULL if malformed */
const char *js_skip(const char *p, const char *e);
/* p at '{': value of member key, or NULL */
const char *js_get(const char *obj, const char *e, const char *key);
/* p at '[': i-th element, or NULL */
const char *js_at(const char *arr, const char *e, int i);
/* first occurrence of "key": anywhere after p (text search); value pointer or NULL */
const char *js_find(const char *p, const char *e, const char *key);
/* decode string value at p into UTF-8 out; returns length or -1 */
int js_str(const char *p, const char *e, char *out, size_t cap);
/* text of a YouTube-style text value: "string", {"simpleText":..},
 * {"content":..} or {"runs":[{"text":..},..]}; returns length or -1 */
int js_text(const char *p, const char *e, char *out, size_t cap);
/* number or string value as text */
int js_scalar(const char *p, const char *e, char *out, size_t cap);
/* follow a dotted path of object keys, e.g. "data.children" */
const char *js_path(const char *obj, const char *e, const char *path);

#endif

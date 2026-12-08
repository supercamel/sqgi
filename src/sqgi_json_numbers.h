#ifndef SQGI_JSON_NUMBERS_H
#define SQGI_JSON_NUMBERS_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Locale-independent, bounded conversions. Zero means use the legacy fallback. */
size_t sqgi_json_format_double(char *out, size_t capacity, double value);
/* Same as sqgi_json_format_double, but ensures a '.' or 'e' is present so
 * integer-valued floats preserve their fractional JSON/Squirrel type. */
size_t sqgi_json_format_double_json(char *out, size_t capacity, double value);
int sqgi_json_parse_double(const char *begin, const char *end, double *value);
#ifdef __cplusplus
}
#endif
#endif

#pragma once
#include <squirrel.h>
#ifdef __cplusplus
extern "C" {
#endif
void sqgi_kernel_register(HSQUIRRELVM v);
SQRESULT sqgi_kernel_load_file(HSQUIRRELVM v, const char *filename);
#ifdef __cplusplus
}
#endif

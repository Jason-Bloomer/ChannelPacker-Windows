/* Channel Packer - internals shared between core source files. */
#ifndef CP_INTERNAL_H
#define CP_INTERNAL_H
#include "cp_core.h"

void      cp_seterr(char *err, int errlen, const char *msg);
cp_image *cp_alloc(int w, int h, cp_type type);
void      cp_analyze(cp_image *img);
void      cp_row_to_float(const cp_image *img, int y, float *row /* w*4 */);

cp_image *cp_load_dds_mem(const unsigned char *buf, size_t len, char *err, int errlen);
#ifdef _WIN32
cp_image *cp_load_wic(const char *path_utf8, char *err, int errlen);
#endif

#endif

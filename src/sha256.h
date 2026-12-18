#ifndef KPM_SHA256_H
#define KPM_SHA256_H

#include <stddef.h>

void kp_sha256_hex(const void *data, size_t len, char out[65]);
int kp_sha256_file(const char *path, char out[65]);

#endif /* KPM_SHA256_H */

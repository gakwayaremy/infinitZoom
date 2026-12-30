#pragma once
#include <stdint.h>

void iz_portal_open(void (*ready)(int fd, uint32_t node), void (*refused)(const char *why));
void iz_portal_close(void);

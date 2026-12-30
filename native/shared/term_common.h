#pragma once
#include <stddef.h>

/* The script that hands shell output to the page. Free the result. */
char *iz_term_output(const unsigned char *bytes, size_t len);
/* What the person typed, as sent by the page. Free the result. */
unsigned char *iz_term_decode(const char *coded, size_t *len);

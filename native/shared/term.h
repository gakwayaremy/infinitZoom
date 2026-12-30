#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct IZTerm IZTerm;

/* Each platform runs `script` in the terminal page of `item` if its terminal
   still has this serial, on the main thread, then frees `script`. */
void iz_term_post(uint64_t item, uint64_t serial, char *script);

/* A message from the page: "r<cols>,<rows>" sizes (and first starts) the shell,
   "d<base64>" types into it, "a<bytes>" says output was drawn, "n" restarts. */
void iz_term_message(IZTerm **term, uint64_t item, const char *message);
void iz_term_close(IZTerm **term);
uint64_t iz_term_serial(const IZTerm *term);

/* The whole terminal page, built from the files in `folder`. Free the result. */
char *iz_term_page(const char *folder);

#ifndef VCS_IME_H
#define VCS_IME_H

#include <stddef.h>

/* Opens native PS Vita SceImeDialog to edit a UTF-8 string.
 * Returns 1 if user confirmed (and out_utf8 is updated), 0 if cancelled. */
int vcs_ime_edit_text(const char *dialog_title_utf8,
                      const char *initial_utf8,
                      char *out_utf8,
                      size_t out_cap,
                      int is_password);

#endif /* VCS_IME_H */

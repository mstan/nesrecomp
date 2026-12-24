/* Where the player's files live: beside the executable, or beside the outer
 * .AppImage (the executable itself sits in a read-only mount there). The same
 * folder as config.ini (cyc_settings_default_path), but UTF-8 on every host.
 * Bundled read-only assets keep using SDL_GetBasePath(). */
#ifndef CYC_USER_PATH_H
#define CYC_USER_PATH_H

#include <SDL.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* out = <folder>/<leaf>. False (and out empty) when it does not fit or the
 * folder is unknown. */
static inline bool cyc_user_path(char *out, size_t n, const char *leaf)
{
    int length = -1;
#if !defined(_WIN32) && !defined(__APPLE__)
    const char *image = getenv("APPIMAGE");
    if (image && image[0] == '/')
        length = snprintf(out, n, "%.*s/%s", (int)(strrchr(image, '/') - image), image, leaf);
    else
#endif
    {
        char *base = SDL_GetBasePath();
        if (base) { length = snprintf(out, n, "%s%s", base, leaf); SDL_free(base); }
    }
    if (length >= 0 && (size_t)length < n) return true;
    if (n) out[0] = 0;
    return false;
}

#endif

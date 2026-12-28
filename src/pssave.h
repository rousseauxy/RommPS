/* The console's own saves (PS4 and PS5 games) as loose files that name nobody,
 * and back into a save of whoever plays. A save is an image only the console
 * opens, made for one user:
 *   <home>/<user>/savedata[_prospero]/<title id>/sdimg_<name>   the image
 *   .../<name>.bin                                              a PS4 save's key
 *   <home>/<user>/savedata[_prospero]_meta/user/<title id>/     its picture
 *   the console's list of saves (savedb.h)
 * As files, and so in RomM's zip:
 *   <title id>/<name>/...                  what's in it (shadPS4 keeps them the same way)
 *   <title id>/_rommps/<name>.json         its line in the list
 *   <title id>/_rommps/<name>.header       the header of a PS5 save that has its param.sfo there
 * The copies the console makes of its own (sce_bu_*) stay out. */
#ifndef ROMM_PSSAVE_H
#define ROMM_PSSAVE_H

#include <stddef.h>
#include <time.h>

/* Where the copy of the saves in folder is kept, in the data folder. -1 when
 * folder isn't one of the console's save folders. */
int pssave_copy_dir(const char *folder, char *out, size_t n);

/* Whether a save can be made for the user folder is of: the account it's to
 * name comes from their other saves, so there has to be one. */
int pssave_known_user(const char *folder);

/* Brings copy in line with the game's saves in folder: what's in them, the
 * owner blanked. Only saves that changed are opened. mtime: the last one's.
 * as_is: the copy as it was made last, without looking (the game is open).
 * broken: how many the console calls broken. Those keep the copy made of them
 * while they were whole, if there is one.
 * 0, also with no saves; -1 when one can't be opened, or isn't as expected, or
 * there are only broken ones: then nothing should sync. */
int pssave_take(const char *folder, const char *copy, int as_is, time_t *mtime, int *broken);

/* The files under from (its <title id> folder) made into saves of the user
 * folder is of, over the ones by the same name. Each is made anew, opened and
 * compared before the first one there is touched. 0; -1 when something failed,
 * with the saves there as they were; -2 when from isn't files of this kind;
 * -4 when the game was opened meanwhile: nothing was touched. */
int pssave_put(const char *from, const char *folder);

#endif

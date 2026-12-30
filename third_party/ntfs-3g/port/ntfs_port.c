/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * What libntfs-3g expects from its surroundings. This takes the place of its
 * own misc.c, security.c, acls.c and ea.c, most of which is about the users of
 * a PC. */
#include "config.h"

#include <stdlib.h>

#include "types.h"
#include "attrib.h"
#include "ea.h"
#include "layout.h"
#include "logfile.h"
#include "misc.h"
#include "security.h"

/* See ENUM_OF in config.h. With wrong widths everything compiles, but no drive can be read. */
_Static_assert(sizeof(MFT_RECORD) == 48, "wrong enum width");
_Static_assert(sizeof(ATTR_RECORD) == 72, "wrong enum width");
_Static_assert(sizeof(STANDARD_INFORMATION) == 72, "wrong enum width");
_Static_assert(sizeof(FILE_NAME_ATTR) == 66, "wrong enum width");
_Static_assert(sizeof(INDEX_HEADER) == 16, "wrong enum width");
_Static_assert(sizeof(INDEX_ENTRY_HEADER) == 16, "wrong enum width");
_Static_assert(sizeof(VOLUME_INFORMATION) == 12, "wrong enum width");
_Static_assert(sizeof(RESTART_AREA) == 48, "wrong enum width");

int ntfs_errno;

/* ---- Memory. The C library sets its own errno, not ours. ---- */

static void *checked(void *memory)
{
    if (!memory)
        errno = ENOMEM;
    return memory;
}

void *ntfs_malloc(size_t size)
{
    return checked(malloc(size));
}

void *ntfs_calloc(size_t size)
{
    return checked(calloc(1, size));
}

void *ntfs_realloc(void *memory, size_t size)
{
    return checked(realloc(memory, size));
}

void ntfs_free(void *memory)
{
    free(memory);
}

/* ---- Access rights. The Xbox has no users. New files get a descriptor of
 * their own that lets everyone in, as ntfs-3g does without a user mapping.
 * The shared descriptors in $Secure are not needed for that. ---- */

int ntfs_open_secure(ntfs_volume *volume)
{
    (void)volume;
    return 0;
}

int ntfs_close_secure(ntfs_volume *volume)
{
    (void)volume;
    return 0;
}

int ntfs_sd_add_everyone(ntfs_inode *inode)
{
    static const u8 DESCRIPTOR[] = {
        1, 0, 0x04, 0x80,                                   /* revision, self-relative, has an access list */
        20, 0, 0, 0,                                        /* offset of the owner */
        36, 0, 0, 0,                                        /* offset of the group */
        0, 0, 0, 0,                                         /* no system access list */
        52, 0, 0, 0,                                        /* offset of the access list */
        1, 2, 0, 0, 0, 0, 0, 5, 32, 0, 0, 0, 0x20, 2, 0, 0, /* owner: administrators, S-1-5-32-544 */
        1, 2, 0, 0, 0, 0, 0, 5, 32, 0, 0, 0, 0x20, 2, 0, 0, /* group: administrators */
        2, 0, 28, 0, 1, 0, 0, 0,                            /* access list of 28 bytes with one entry */
        0, 3, 20, 0,                                        /* allow, inherited by files and folders, 20 bytes */
        0xFF, 0x01, 0x1F, 0,                                /* full control */
        1, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0,                 /* everyone, S-1-1-0 */
    };
    return ntfs_attr_add(inode, AT_SECURITY_DESCRIPTOR, AT_UNNAMED, 0, DESCRIPTOR, sizeof(DESCRIPTOR));
}

/* Only for sockets, pipes and devices of Linux, which this program never creates. */
int ntfs_ea_set_wsl_not_symlink(ntfs_inode *inode, mode_t type, dev_t device)
{
    (void)inode, (void)type, (void)device;
    errno = EOPNOTSUPP;
    return -1;
}

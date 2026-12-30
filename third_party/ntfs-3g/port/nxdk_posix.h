/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The few POSIX definitions that libntfs-3g refers to and nxdk lacks. */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <strings.h> /* ffs */

typedef int64_t off_t;
typedef int ssize_t;
typedef uint32_t mode_t;
typedef uint32_t dev_t;
typedef uint32_t uid_t;
typedef uint32_t gid_t;
typedef int pid_t;

#define __timespec_defined 1 /* <time.h> has it, the library must not define its own */

#define O_RDONLY 0
#define O_RDWR 2

/* The library also knows links, pipes, sockets and devices. We only ever ask
 * it to create files and folders. */
#define S_IFMT 0170000
#define S_IFIFO 0010000
#define S_IFCHR 0020000
#define S_IFDIR 0040000
#define S_IFBLK 0060000
#define S_IFREG 0100000
#define S_IFLNK 0120000
#define S_IFSOCK 0140000
#define S_ISDIR(mode) (((mode) & S_IFMT) == S_IFDIR)
#define S_ISREG(mode) (((mode) & S_IFMT) == S_IFREG)
#define S_ISLNK(mode) (((mode) & S_IFMT) == S_IFLNK)

#define major(device) ((device) >> 8)
#define minor(device) ((device) & 0xFF)

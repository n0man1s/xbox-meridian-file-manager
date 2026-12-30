/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Build configuration of libntfs-3g, instead of the file that its configure
 * script would make. Everything that the library needs from its surroundings
 * and nxdk does not have comes from this folder. */
#pragma once

#define HAVE_ERRNO_H 1
#define HAVE_LIMITS_H 1
#define HAVE_LOCALE_H 1
#define HAVE_STDARG_H 1
#define HAVE_STDDEF_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1
#define HAVE_TIME_H 1
#define HAVE_FFS 1
#define HAVE_DAEMON 1
#define HAVE_STRSEP 1
#define WORDS_LITTLEENDIAN 1
#define NO_NTFS_DEVICE_DEFAULT_IO_OPS 1 /* src/core/ntfs_device.cpp takes their place */

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <strings.h> /* ffs */

#ifdef NXDK
#include "nxdk_posix.h"
#else
#define HAVE_FCNTL_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_UNISTD_H 1
#define MAJOR_IN_SYSMACROS 1
#include <fcntl.h>
#include <sys/stat.h>
#undef linux /* the tests on a PC work with disk images, which take no ioctls either */
#endif

/* The enums in structures on the disk are one to eight bytes wide. GCC takes the
 * width from the attribute "packed". Clang ignores that when it builds for the
 * Visual C++ ABI, as nxdk does, so it has to be told the type. */
#if defined(__clang__) || defined(__cplusplus)
#define ENUM_OF(type) : type
#else
#define ENUM_OF(type)
#endif

/* The library reports and tests errors with errno, but nxdk shares that among
 * all threads. A variable of its own keeps other threads out. */
#ifdef __cplusplus
extern "C" int ntfs_errno;
#else
extern int ntfs_errno;
#endif
#undef errno
#define errno ntfs_errno

/* Names are always UTF-8 here. Without this, the library also contains
 * conversions by means of the C locale, which nxdk does not have. */
#undef MB_CUR_MAX

/* There is nobody to read the messages of the library. This leaves them out of the program. */
#include <ntfs-3g/logging.h>
#define ntfs_log_redirect ntfs_log_do_nop

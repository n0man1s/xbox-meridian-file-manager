// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Everything of the library NTFS-3G that the app uses. To be included after all
// other headers, because it defines names such as TRUE, S_IFDIR and errno, which
// is a variable of the library's own (see third_party/ntfs-3g/port/config.h).

#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

extern "C" {
#include "config.h"

#include <ntfs-3g/attrib.h>
#include <ntfs-3g/device.h>
#include <ntfs-3g/dir.h>
#include <ntfs-3g/inode.h>
#include <ntfs-3g/layout.h>
#include <ntfs-3g/types.h>
#include <ntfs-3g/volume.h>
}

#undef min
#undef max

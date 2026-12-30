# NTFS-3G in Meridian File Manager

`libntfs-3g/` and `include/` are the part of the library of
[NTFS-3G](https://github.com/tuxera/ntfs-3g) that the app needs, from commit
02314e9 of December 18, 2026. It is free software under the GNU General Public
License, version 2 or later (`COPYING`), and belongs to the authors named in
its files.

## Changes to the original

`changes.patch` has them all.

- `ENUM_OF` gives the enums in structures on the disk a fixed width. The original
  relies on an attribute that Clang ignores when it builds for the Xbox.
- When the second copy of the file table's start does not match, which happens
  when a drive is pulled out, the volume is opened for reading only. The original
  refuses to open it at all.
- Files that were emptied on Windows can be opened. Since December 17, 2026 the original
  takes them for damaged, because the number of their last cluster is -1.
- Flags of a volume that the library does not know are kept when others change.
- Mounting a volume writes nothing. The original moves what Windows notes about its own
  transactions (`$TXF_DATA`) into the record of the root folder, if it is stored elsewhere.
- The app tells the library how many clusters are free in each part of the volume, and
  the library keeps these numbers up to date. It does not search parts without any,
  which would take minutes on a large drive that is nearly full.
- When only small gaps are left, all of them are used. The original gives up while there
  is still space, and may look for some behind the end of the volume.
- At the end of a file, zeros are only written up to the next multiple of 4 KB. The original
  fills the whole cluster, which can have 2 MB, again after each piece of the file.
- The file table gets up to 16 records at once, for which it has space already. The original adds one for
  each new file, and writes the start of the table and its second copy every time.
- The time of a folder is only saved if it has changed. The original saves the same one again for each
  of many small files, in the folder's record and in the folder above it.
- When a file cannot be deleted because of a read error, the memory for it is freed.
- When a file is deleted, its entries in the volume's lists of object IDs and of reparse
  points are removed. The original only finds these lists while upper and lower case
  are ignored.

## What is not from NTFS-3G

`port/` replaces what the library expects from its surroundings, on the Xbox and
in the tests: a configuration (which also leaves out the library's messages), the few types and
constants of POSIX that nxdk lacks, and simple versions of the parts for memory and access rights.
New files and folders let everyone in, which is also what NTFS-3G does unless it is told about users.

The disk itself comes from `src/core/ntfs_device.cpp`.

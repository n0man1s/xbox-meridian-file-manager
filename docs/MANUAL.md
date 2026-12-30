# Manual

- [Drives](#drives)
- [Copying, moving and deleting](#copying-moving-and-deleting)
- [Launching programs](#launching-programs)
- [The on-screen keyboard](#the-on-screen-keyboard)
- [Editing text files](#editing-text-files)
- [Formatting a USB drive](#formatting-a-usb-drive)
- [Critical files](#critical-files)
- [NTFS drives](#ntfs-drives)
- [Good to know](#good-to-know)

## Drives

![The list of drives](drives.png)

Every partition that can be read gets its own name. The labels show:

1. The file system: `FAT12`, `FAT16`, `FAT32`, `exFAT`, `NTFS`, `FATX` or `XDVDFS`. A drive that cannot be opened is
   gray and says `Unknown format`, `Unreadable` or `Not responding`, or the name of its file system if that is damaged.
2. The partition table: `MBR`, `GPT`, `Xbox` (the layout of Xbox hard drives) or `no partitions`.

Sectors can have 512 to 4096 bytes. The formats of the Xbox 360 are not supported.

A drive needs a moment after it is plugged in. A notice at the bottom right shows a spinner until it is ready. A drive
that has not answered after 30 seconds is listed as `Not responding`. One that is plugged in while files are being
copied has to wait until that is finished.

The same notice can show up for `F:` after the start, because the Xbox reads the whole file table of a partition when it
is used for the first time. Everything else works in the meantime.

These capacities have been tested with disk images that were filled up to the end:

| Format | Capacities |
|---|---|
| FAT16 | 2 and 4 GB |
| FAT32 | 4 GB to 2 TB |
| exFAT | 32 GB to 4 TB |
| NTFS | 2 GB to 4 TB |
| FATX | Hard drives of 2 GB to 2 TB, memory units of 8 MB to 64 GB |

## Copying, moving and deleting

![The menu](menu.png)

Mark items with **Y**, or just put the cursor on one, and open the menu with **White**, **X** or **Start**. Copy and
move go to the folder in the other panel, so open the target folder there first. The menu names its side and its drive,
such as `Copy to Right Panel (Xbox HDD)`. It does not offer them while the other panel shows the list of drives, a disc
or a write-protected drive.

**B** cancels at any time. Files that are complete stay, and the one that was being copied is removed again.

When a file is replaced, the old one stays until the new one is complete. Only if there is no room for both, the old one
is removed first.

## Launching programs

![The question before a program is launched](launch.png)

**A** on an `.xbe` file asks whether to launch it. The question shows the name and the icon that are inside of the file.
If there is no name, or one in letters that the font does not have, such as Japanese, it shows the name of the file.
Many homebrew programs have no icon.

A file that is not an Xbox program is not launched, whatever its name is. The Xbox itself cannot launch programs from
USB drives and memory units, so copy them to the hard drive first.

## The on-screen keyboard

![Editing a line](editor-keyboard.png)

| Button | Action |
|---|---|
| D-pad, sticks | Move |
| A | Type |
| X | Erase |
| Y | Space |
| White, or pressing the left stick | Shift |
| Black | Symbols, and back to letters |
| Triggers | Move the caret |
| Back | Go to the start of the text, or to its end |
| Start | Done |
| B | Cancel |

Moving, typing and erasing repeat while the button is held. The key `é` shows letters with accents.

## Editing text files

![The menu of a line](editor-menu.png)

Press **A** on a file such as `.ini`, `.cfg`, `.txt` or `.xml`. For any other file, choose `Edit as text` in the menu.

| Button | Action |
|---|---|
| Up and down | Move from line to line |
| Triggers | One page up or down |
| Left and right | Scroll sideways. `‹` and `›` show where a line goes on |
| A | Edit the line |
| White, X or Start | Menu: edit, copy, move or delete the line, add a blank line, save the file |
| Y | Undo the last change. Pressing it again repeats the change |
| B or Back | Close. Asks whether to save if something has changed |

- What you did not change stays as it is, byte by byte: the line endings, the encoding, and a byte order mark. The
  editor knows UTF-8 and Windows-1252, but not UTF-16.
- A file can have up to 1 MB and 65536 lines.
- On a disc or a write-protected drive, text can only be read. The menu says `Show as text` there.
- The text is saved as a new file first, which then takes the place of the old one, so there has to be room for both. If
  the power fails in between, there may only be `settings (2).ini`, for example. Rename it to `settings.ini` in this
  program, even if both files are there: they can be [the same one](#good-to-know). Only if the program says
  `Name already exists`, the one with the number may be incomplete and can be deleted.
- If saving fails, your changes stay in the editor. You can pull a flash drive out, put it in order on a PC, plug it in
  again and save then. It has to get its old name, such as `USB1:`, and the file on it must not have changed.
- On an NTFS drive, saving a file removes what only Windows keeps with it: compression, alternate data streams, more
  names for the same file, and permissions of its own.

## Formatting a USB drive

![The question before a drive is erased](format.png)

Move the cursor to a USB drive in the list of drives, open the menu and choose `Format USB1:`.
**This erases the whole drive**, with all of its partitions.

1. Choose the file system. **FAT32** works almost everywhere, also in other Xbox programs, but no file can be larger
   than 4 GB. **exFAT** takes larger files, but few other Xbox programs can read it. A drive that is too small or too
   large for one of them does not get the choice.
2. Type a name of up to 11 characters. FAT32 only has capital letters.
3. Check what is on the drive now, and choose `Erase`.

The hard drive of the Xbox cannot be formatted, and neither can discs. If the drive has been swapped for another one in
the meantime, nothing is erased.

Everything that is written is read back and compared. This also finds drives that pretend to be larger than they are,
because marks all over the drive have to be there afterwards. It is not a complete test of the drive.

The drive becomes usable at the very end. If it is pulled out before that, has an error, or the formatting is canceled
with **B**, it has to be formatted again. Most drives take less than a minute, but a FAT32 drive of 1 TB takes about
eight.

The drive gets a single partition that begins at 1 MB, in an MBR, or in a GPT if it is too large for that (usually above
2 TB). FAT32 has clusters of 32 KB, or less on drives below 4 GB. exFAT has the cluster sizes that Windows chooses: 4 KB
below 256 MB, 32 KB below 32 GB, and 128 KB from there on.

## Critical files

![The warning](warning.png)

Before something critical on the Xbox hard drive is deleted, moved, renamed, replaced or edited, a warning says why it
is critical and asks to confirm. `Replace all` does not include critical files. For these, the warning offers
`Replace all, even critical files`. A folder with something critical in it is critical, too.

| Where | What | Why |
|---|---|---|
| `C:` | Everything | The Xbox starts from there: Microsoft's dashboard (`xboxdash.xbe`), the dashboards that modchips look for (`evoxdash.xbe` and others), and the files of soft-mods |
| Any other drive of the size of `C:` (500 MB) with `xboxdash.xbe` in its root | Everything | Some soft-mods show the contents of a file as `C:`. The real one is there too, usually as `N:` |
| `E:`, `F:` and up | `UDATA` and `TDATA`, but not the single games in them | Saved games, downloaded content and game updates |
| | `XBMC4Gamers` (also in `Apps` or `Applications`), `XBMC4Xbox`, `XBMC`, `Dashboard`, `Dash` and `Alt Dashboard` with everything in them. `XBMC-Emustation`, its `default.xbe` and its `system` folder. In the root: `default.xbe`, `dashboard.xbe`, `evoxdash.xbe` and `XBMC.xbe`, the `.cfg` files of the same names, `evox.ini`, `config.xml` and `Dashloader.ini` | Dashboards that the Xbox may start, and their settings |
| | `Cerbios`, `x2config.ini` | Settings of modchips |
| | `UDATA\21585554`, `UDATA\rescuedash`, `TDATA\rescuedash`, `NKP11`, `Prep` | Parts of soft-mods and their rescue menus |
| | `Backups`, `backup`, `PrometheOS\Backup` | Copies of the EEPROM and the BIOS, for repairs |

The text editor also warns before the first change of these files, on every drive, because they may be on their way to
where an Xbox reads them:

| Name | What reads it | What a mistake can do |
|---|---|---|
| `cerbios.ini`, `ind-bios.cfg`, `x2config.ini` | The BIOS of a modchip or a soft-mod: Cerbios, iND-BiOS, Xecuter 2 | The Xbox becomes unstable or does not start |
| `boot.cfg`, `bios.cfg`, `reco.cfg` | The Phoenix BIOS Loader, which starts a BIOS on soft-modded consoles | The Xbox does not start |
| `evoxdash.cfg` | A small program that starts the dashboard named in the first line | The Xbox does not start |
| `evox.ini`, `config.xml`, `Dashloader.ini`, `guisettings.xml`, `profiles.xml`, `gamepad.xml` | The dashboards EvolutionX, UnleashX, Dashloader and XBMC | The dashboard loses its settings or does not start |

The lists are in `src/core/critical_items.cpp`. A dashboard in any other place is not recognized.

## NTFS drives

- **Eject the drive on the PC before you pull it out** ("Safely Remove Hardware"). Otherwise Windows can leave changes
  half finished, and only Windows can finish them. Such a drive can be read here but not changed, and the program says
  so. Let Windows check it (or run `chkdsk X: /f` with the letter of the drive), and eject it.
- The same happens if the drive is pulled out of the Xbox, or fails, while something is written to it. In the worst
  case, a folder cannot be opened until Windows has repaired the drive.
- The free space of a large drive takes a moment to appear: about 8 seconds for 256 GB and a minute for 2 TB. Copying
  starts as soon as enough space has been found.
- If a drive becomes full, or a part of it cannot be read, in the middle of a change, the whole change is taken back.
- Compressed files can be read, except for those that were compressed with `compact /exe`. New files are not compressed.
- Encrypted files cannot be read, and neither can files whose contents are somewhere else, such as symbolic links and
  files that are kept in a cloud.
- New files and folders can be used by every user of a PC.

## Good to know

- FAT32 is a good choice for a flash drive that is mainly used with the Xbox.
- FAT and FATX hold files of up to 4 GB. The program says so before it copies a larger one.
- FATX allows names of 42 characters from the Western European character set. On an Xbox drive, longer names are
  shortened and other characters become `_`.
- If a flash drive is pulled out during a copy, or a write error happens, the file that was being written is incomplete.
  Copy it again. A check of the drive on a PC (`chkdsk`) gives back space that is still taken.
- If a flash drive is pulled out just when something on it is moved or renamed, a file or folder can have both names
  afterwards. **Do not delete one of them**, because that would destroy the other. Move or rename it once more in the
  same way in this program. That only takes the old name away.
- If a drive reports errors more than once, it is probably failing. Save its files elsewhere.
- Items with damaged names that nothing could open are not shown, so their folder can seem to be empty and still cannot
  be deleted. Let a PC check the drive.
- A flash drive with FATX and without a partition table is taken for a memory unit, as the Xbox does. A PC program that
  formats one has to use sectors of 4096 bytes.
- `X:`, `Y:` and `Z:` are left out because games use them as a cache and erase them.
- If the dashboard's video mode cannot be used, the program switches to 640x480. Some televisions stay dark for several
  seconds then.

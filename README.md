# Meridian File Manager

A modernized file manager for the original Xbox, with improved USB flash drive compatibility and write speeds. Modeled after XBMC4Gamers, with many QoL improvements.

| | |
|---|---|
| ![The list of drives](docs/drives.png) | ![Copying a folder](docs/copying.png) |
| ![The text editor](docs/editor.png) | ![Warning about a critical file](docs/warning.png) |

## Features

- Reads and writes USB drives with FAT12/16/32, exFAT, NTFS or FATX, plus the Xbox hard drive and memory units
- Detailed information about partition types and volume sizes
- Optimized for faster copy operations than XBMC4Gamers and UnleashX (Meridian: 1000 kb/s average, XBMC: 680 kb/s average)
- Copy, move, rename and delete. Copying shows estimated time left
- Text editor for `.ini`, `.cfg`, `.txt`, `.xml` and the like
- Launches `.xbe` executables from the hard drive (or disc)
- Format USB drives as FAT32 or exFAT
- Warns you before you change or delete critical files the Xbox (or dashboard) needs to boot
- HD support - Uses the same video resolution as your dashboard

Xbox 360 drives aren't supported.

## Installing

You need a modded Xbox, and an adapter from a controller port to USB if you want to use flash drives.

1. Download the zip from the [releases page](../../releases) and unpack it.
2. Copy `default.xbe` and `default.tbn` (the icon) into a new folder where your dashboard looks for apps, for example
   `E:\Apps\Meridian File Manager\`.
3. Start it from the dashboard.

`F:` works too, but if that partition has a large amount of content, the app takes a few seconds longer to start.

## Controls

| Button | |
|---|---|
| D-pad, sticks | Move. Left and right switch panels |
| A | Open a folder, launch an `.xbe`, edit a text file |
| B | Go up a folder |
| Y | Mark files |
| White, X or Start | Menu (copy, move, rename, delete, format...) |
| Triggers | Page up and down |
| Back | Exit to the dashboard |

Copies go to whatever folder is open in the other panel, so open that one first.

The [manual](docs/MANUAL.md) covers the on-screen keyboard, the text editor, formatting, and which files you get warned
about.

## Before you use it

- Eject NTFS drives in Windows before you unplug them. If you don't, they may be read-only here until Windows has
  checked them.
- Unplug your flash drives before you start Microsoft's dashboard. It can mistake them for memory units and
  [erase them](https://consolemods.org/wiki/Xbox:USB_Device_Compatibility_List) without asking.
- Don't pull a drive while it's being written to.
- The original Xbox is stuck on USB 1.1, so 1 MB/s is about as fast as it gets.
- You can't launch programs from USB, copy them to the hard drive first.

## Building

Install [nxdk](https://github.com/XboxDev/nxdk/wiki/Getting-Started) and Python 3, then:

```sh
eval "$(/path/to/nxdk/bin/activate -s)"
make                          # bin/default.xbe (the icon is icon/default.tbn)
make GEN_XISO=meridian.iso    # also makes a disc image for emulators
```

Version 1 was built with nxdk commit `112f0f4` and clang 18. Stay away from clang 19.0 to 20.1.2, nxdk warns that they
can break optimized builds.

The file systems are in `src/core`, the interface in `src/ui`, and the code that only runs on an Xbox in `src/xbox`.
`tests/run.sh` runs the tests on a Linux PC. It needs root and the packages listed at the top of the script.

## Credits

- Claude/AI-assisted in the development, particularly NTFS features.
- [XBMC4Gamers](https://github.com/Rocky5/XBMC4Gamers) and XBMC, whose file manager this one is modeled after. The code is
  new.
- [nxdk](https://github.com/XboxDev/nxdk) and libusbohci
- [FatFs](http://elm-chan.org/fsw/ff/) by ChaN for FAT and exFAT
- [NTFS-3G](https://github.com/tuxera/ntfs-3g) for NTFS
- [DejaVu Sans Condensed](https://dejavu-fonts.github.io), the font

The list of files that trigger a warning comes from
[Rocky5's soft-mod](https://github.com/Rocky5/Xbox-Softmodding-Tool), [Dashloader](https://github.com/Rocky5/Dashloader),
[XBMC4Gamers](https://github.com/Rocky5/XBMC4Gamers-Source),
[PrometheOS](https://github.com/Team-Resurgent/PrometheOS-Firmware), [Roswell](https://github.com/XboxDev/roswell) and
the [ConsoleMods wiki](https://consolemods.org/wiki/Xbox:Dashboard_Installation).

## License

[GPL](LICENSE), version 3 or later, with no warranty. The bundled libraries and the font have their own licenses in
`third_party`. Not affiliated with Microsoft.

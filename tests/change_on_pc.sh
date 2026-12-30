#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Changes an unplugged flash drive as a PC could do it. ui_test calls this for the word pc:<change>.
#
# usage: pc_drive=<image> tests/change_on_pc.sh <change>
set -euo pipefail

case $1 in
fill) # leaves no room for anything else on a FAT drive
    free_bytes=$(mdir -i "$pc_drive" ::/ | grep "bytes free" | tr -dc 0-9)
    head -c "$free_bytes" /dev/zero | mcopy -Q -i "$pc_drive" - ::/filler ;;
empty) # takes that back
    mdel -i "$pc_drive" ::/filler ;;
rename) # gives settings (2).ini the name of the file that it should have replaced
    mren -i "$pc_drive" "::/settings (2).ini" ::/settings.ini ;;
settings) # has another text in settings.ini on a FAT drive
    printf 'changed by a PC' | mcopy -Q -o -i "$pc_drive" - ::/settings.ini ;;
repair) # an NTFS drive that was pulled out
    ntfsfix --clear-dirty "$pc_drive" ;;
*)
    exit 1 ;;
esac

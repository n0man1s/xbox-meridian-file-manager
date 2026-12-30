#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Tests the app on freshly formatted disk images, except for the parts that need a real Xbox. Most images are then
# checked by tools that share no code with the app. The tools of ntfs-3g do share code with it, so check_ntfs.py has
# the last word about NTFS.
#
# Needs Linux and root rights, because it uses loop devices and mounts images with FUSE, and also:
# - up to 8 GB of free space in $TMPDIR, or in /tmp if that is not set. The more processors, the more it takes.
# - GCC or Clang with C++17 and the address and undefined behavior sanitizers, and Python 3.9 or later
# - these packages of Debian or Ubuntu: cmake ninja-build dosfstools mtools exfatprogs exfat-fuse ntfs-3g attr psmisc
#   fdisk gdisk e2fsprogs python3-venv
# - these packages from PyPI: pyfatx (https://github.com/mborgerson/fatx) and numpy 2 or later
#
# sudo does not find a virtual environment of Python by itself. This is how it does:
#   python3 -m venv ~/xbox-tests && ~/xbox-tests/bin/pip install pyfatx 'numpy>=2'
#   sudo env PATH="$HOME/xbox-tests/bin:$PATH" tests/run.sh
#
# usage: tests/run.sh [build folder]
# The build folder is tests/build if none is given. Pictures of the user interface go to "screenshots" in there.

set -euo pipefail
export LC_ALL=C.UTF-8 # file names in the images are not all ASCII

[ "$(id -u)" = 0 ] || { echo "This needs root rights. The head of the script has more about that."; exit 1; }

tests=$(cd "$(dirname "$0")" && pwd)
build=${1:-$tests/build}
images=$(mktemp -d)
sector_size=512 # of the drives, unless a job says otherwise

clean_up() { # also after Ctrl+C, and after a job that failed while it used a drive
    local folder device
    wait || true

    for folder in "$images"/*/*.mounted; do mountpoint -q "$folder" && umount "$folder" || true; done
    losetup -nO NAME,BACK-FILE | grep -F "$images/" | while read -r device _; do losetup -d "$device"; done || true

    rm -rf "$images"
}
trap clean_up EXIT

cmake -S "$tests" -B "$build" -G Ninja > /dev/null
ninja -C "$build" > "$images/build.log" || { cat "$images/build.log"; exit 1; }
mkdir -p "$build/screenshots"

check_fat() { # image
    fsck.fat -n "$1"
    mkdir "$1.files"
    mcopy -s -n -Q -i "$1" ::/ "$1.files/"
    "$tests/check_image.py" "$1.files"
}

mount_exfat() { # image
    mkdir "$1.mounted"
    local device
    device=$(losetup --find --show --read-only "$1")
    mount.exfat-fuse -o ro "$device" "$1.mounted"
    losetup -d "$device" # goes away as soon as it is unmounted
}

unmount() { # folder
    local attempt
    for attempt in {1..50}; do
        umount "$1" 2> /dev/null && return
        sleep 0.1 # Another program is looking into the folder at this moment.
    done

    umount "$1"
}

check_exfat() { # image
    fsck.exfat -n "$1"
    mount_exfat "$1"
    "$tests/check_image.py" "$1.mounted"
    unmount "$1.mounted"
}

test_fat() { # size, expected file system, mkfs.fat options...
    local image=$images/drive.img
    truncate -s "$1" "$image"
    mkfs.fat "${@:3}" "$image"

    "$build/volume_test" "$image" "$2" "$sector_size"
    check_fat "$image"
    "$build/volume_test" --failures "$image" "$sector_size"
}

test_exfat() { # size, mkfs.exfat options...
    local image=$images/drive.img
    truncate -s "$1" "$image"
    mkfs.exfat "${@:2}" "$image"

    "$build/volume_test" "$image" exFAT
    check_exfat "$image"
    "$build/volume_test" --failures "$image"
}

test_fatx() { # size, --hard-drive or --memory-unit, sectors per cluster
    local image=$images/drive.img
    truncate -s "$1" "$image"
    "$tests/make_fatx.py" "$2" "$3" "$image"

    "$build/volume_test" "$image" FATX
    "$tests/check_image.py" --fatx "$image"
    "$tests/check_fatx.py" "$image"
    "$build/volume_test" --failures "$image"
}

test_last_cluster() { # command that formats an image
    local image=$images/drive.img
    truncate -s 8M "$image"
    "$@" "$image"
    "$build/volume_test" --last-cluster "$image"
}

format_ntfs() { # image, size, cluster size
    truncate -s "$2" "$1"
    mkfs.ntfs -Q -F -s "$sector_size" -c "$3" "$1"
}

mount_ntfs() { # image, options...
    mkdir -p "$1.mounted"
    ntfs-3g "${@:2}" "$1" "$1.mounted"
}

unmount_ntfs() { # image
    unmount "$1.mounted"

    # The program behind the mount ends a little later.
    while fuser -s "$1"; do sleep 0.1; done
}

# ntfs_test and check_ntfs.py expect this file to stay as it is.
format_ntfs_with_kept_file() { # image, size, cluster size
    format_ntfs "$@"
    mount_ntfs "$1"
    mkdir "$1.mounted/folder"
    echo kept > "$1.mounted/folder/kept.txt"
    unmount_ntfs "$1"
}

available_bytes() { # image that is mounted
    df --output=avail -B1 "$1.mounted" | tail -n 1
}

test_ntfs() { # size, cluster size
    local image=$images/drive.img
    format_ntfs "$image" "$1" "$2"

    "$build/volume_test" "$image" NTFS "$sector_size"
    "$tests/check_ntfs.py" "$image"
    ntfsresize --info --force "$image"

    mount_ntfs "$image" -o ro
    "$tests/check_image.py" "$image.mounted"
    unmount_ntfs "$image"
}

# What Windows leaves behind when it is not finished with a drive.
test_unfinished_ntfs() {
    local clean=$images/clean.img image=$images/unfinished.img state
    format_ntfs_with_kept_file "$clean" 8M 4096

    for state in marked resized checked journal journal2 mirror asleep; do
        cp "$clean" "$image"
        if [ "$state" = asleep ]; then
            { printf hibr; head -c 8188 /dev/zero; } > "$images/hiberfil.sys"
            ntfscp "$image" "$images/hiberfil.sys" hiberfil.sys
        else
            "$tests/make_unfinished_ntfs.py" "$image" "$state"
        fi

        cp "$image" "$image.before"
        "$build/ntfs_test" unfinished "$image"
        cmp "$image" "$image.before"
    done

    # Lets each request fail.
    mkdir "$images/failures"
    "$build/ntfs_test" failures "$clean" "$images/failures"
    for image in "$images"/failures/*.img; do "$tests/check_ntfs.py" "$image"; done

    "$build/ntfs_test" failing-removals "$clean"
}

# Pulls out a drive after each write.
test_every_step_ntfs() { # test, size, cluster size
    local image=$images/$1.img
    format_ntfs_with_kept_file "$image" "$2" "$3"
    "$build/ntfs_test" "$1" "$image" "$image.log"
    "$tests/check_ntfs.py" --every-step "$image" "$image.log"
}

test_special_ntfs() {
    local image=$images/special.img
    local root=$image.mounted
    format_ntfs "$image" 60M 4096
    mount_ntfs "$image" -o compression,streams_interface=windows
    mkdir -p "$root"/similar/{GAMES,Games,other} "$root"/links/{inner,junction} "$root/unusual/compressed" "$root/short names" \
             "$root/reparse points/folder in a cloud"

    echo upper > "$root/similar/GAMES/file"
    echo mixed > "$root/similar/Games/file"

    echo shared > "$root/links/first"
    ln "$root/links/first" "$root/links/inner/second"
    seq 1000 > "$root/links/one of two"
    ln "$root/links/one of two" "$root/links/two of two"
    "$tests/make_junction.py" "$root/links/junction" 'C:\target'

    local in_a_cloud=0x1a00009004000000ffffffff # tag, length and contents
    echo cloud > "$root/reparse points/file in a cloud"
    setfattr -n system.ntfs_reparse_data -v "$in_a_cloud" "$root/reparse points/file in a cloud"
    setfattr -n system.ntfs_reparse_data -v "$in_a_cloud" "$root/reparse points/folder in a cloud"

    setfattr -n system.ntfs_attrib_be -v 0x00000810 "$root/unusual/compressed"
    seq 50000 > "$root/unusual/compressed/numbers.txt"
    truncate -s 5000000 "$root/unusual/sparse.bin"
    echo end >> "$root/unusual/sparse.bin"
    echo main > "$root/unusual/streams.txt"
    echo hidden > "$root/unusual/streams.txt:second"
    echo object > "$root/unusual/with object ID.txt"
    setfattr -n system.ntfs_object_id -v 0x00112233445566778899aabbccddeeff "$root/unusual/with object ID.txt"
    seq 1000 > "$root/unusual/encrypted.txt"
    touch "$root/unusual/emptied.txt"

    echo one > "$root/short names/a long name one.txt"
    seq 1000 > "$root/short names/a long name two.txt"
    setfattr -n system.ntfs_dos_name -v "ALONGN~1.TXT" "$root/short names/a long name one.txt"
    setfattr -n system.ntfs_dos_name -v "ALONGN~2.TXT" "$root/short names/a long name two.txt"

    unmount_ntfs "$image"
    "$tests/mark_file.py" "$image" encrypted.txt encrypted
    "$tests/mark_file.py" "$image" emptied.txt emptied

    "$tests/check_ntfs.py" "$image"
    "$build/ntfs_test" special "$image"
    "$tests/check_ntfs.py" "$image"
}

# Windows adds a stream to files from the internet, with the address where they are from.
test_ntfs_streams() {
    local image=$images/streams.img size length
    local root=$image.mounted
    format_ntfs "$image" 8M 4096
    mount_ntfs "$image" -o streams_interface=windows
    for size in 200 5000; do
        for length in {0..800..16}; do
            head -c "$size" /dev/zero | tr '\0' c > "$root/$size $length.zip"
            head -c "$length" /dev/zero | tr '\0' s > "$root/$size $length.zip:Zone.Identifier"
        done
    done

    unmount_ntfs "$image"
    "$build/ntfs_test" streams "$image"
    "$tests/check_ntfs.py" "$image"

    mount_ntfs "$image" -o ro,streams_interface=windows
    for size in 200 5000; do
        for length in {0..800..16}; do
            cmp "$root/new $size $length.zip:Zone.Identifier" <(head -c "$length" /dev/zero | tr '\0' s)
        done
    done

    unmount_ntfs "$image"
}

# Files whose records are nearly full, on a volume without a single free cluster.
test_full_ntfs() { # cluster size
    local image=$images/full-$1.img
    local root=$image.mounted i
    format_ntfs "$image" 24M "$1"
    mount_ntfs "$image" -o streams_interface=windows
    mkdir "$root"/{files,links,unused}
    for i in {100..399}; do
        head -c $((420 + i % 90)) /dev/zero | tr '\0' x > "$root/files/a file $i.txt"
        [ $((i % 3)) != 0 ] || setfattr -n system.ntfs_dos_name -v "AFIL~$i.TXT" "$root/files/a file $i.txt"
        [ $((i % 4)) != 0 ] || ln "$root/files/a file $i.txt" "$root/links/second name $i"
        [ $((i % 5)) != 0 ] || echo hidden > "$root/files/a file $i.txt:stream"
        [ $((i % 10)) != 0 ] || touch "$root/unused/$i"
    done

    unmount_ntfs "$image"
    "$build/ntfs_test" full "$image"
    "$tests/check_ntfs.py" "$image"
}

# Many changes in random order, also when there is hardly any space left.
test_random_ntfs() { # test, size, cluster size, seeds...
    local image=$images/$1-$3.img seed
    for seed in "${@:4}"; do
        rm -f "$image"
        format_ntfs "$image" "$2" "$3"
        "$build/ntfs_test" "$1" "$image" "$seed"
        "$tests/check_ntfs.py" "$image"
    done
}

test_fragmented_ntfs() {
    local image=$images/fragments.img
    format_ntfs "$image" 60M 4096
    "$build/ntfs_test" fragments "$image"
    "$tests/check_ntfs.py" "$image"
}

# A large volume with only single free clusters. check_ntfs.py is of no use here, because
# nothing uses the others.
test_scattered_ntfs() { # test, size, cluster size, distance between free clusters[, up to this cluster]
    local image=$images/$1.img
    format_ntfs "$image" "$2" "$3"
    "$tests/scatter_free_space.py" "$image" "${@:4}"
    "$build/ntfs_test" "$1" "$image"
}

# Takes almost all space of a drive away, without writing the contents of the files that take it.
fill_drive() { # image, file system, bytes that stay free
    if [ "$2" != NTFS ]; then
        "$tests/fill_drive.py" "$1" "$3"
        return
    fi

    # The library starts behind the area for the file table, which is an eighth of the drive,
    # and turns to that area last. The space in between is what the test gets.
    mount_ntfs "$1"
    touch "$1.mounted"/{filler,free,filler2}
    local available
    available=$(available_bytes "$1")
    unmount_ntfs "$1"
    ntfsfallocate -l "$((available / 8 * 7 - $3 * 11 / 10))" "$1" filler
    ntfsfallocate -l "$(($3 / 100 * 99))" "$1" free

    mount_ntfs "$1"
    available=$(available_bytes "$1")
    unmount_ntfs "$1"
    ntfsfallocate -l "$((available - 1000000))" "$1" filler2

    mount_ntfs "$1"
    rm "$1.mounted/free"
    unmount_ntfs "$1"
}

# A drive of any capacity on which only the last part is still free.
test_size() { # size, expected file system, formatting command...
    local image=$images/drive.img free=5500000000
    [ "$1" -gt 10000000000 ] || free=$(($1 / 10 * 6))

    truncate -s "$1" "$image"
    "${@:3}" "$image"
    fill_drive "$image" "$2" "$free"

    "$build/size_test" "$image" "$2" "$free"
    case $2 in
    FATX)
        "$tests/check_large_file.py" --fatx "$image" /large/file.bin ;;
    exFAT)
        fsck.exfat -n "$image"
        mount_exfat "$image"
        "$tests/check_large_file.py" < "$image.mounted/large/file.bin"
        unmount "$image.mounted" ;;
    NTFS)
        "$tests/check_ntfs.py" "$image"
        ntfscat "$image" /large/file.bin | "$tests/check_large_file.py" ;;
    *)
        mcopy -i "$image" ::/large/file.bin - | "$tests/check_large_file.py"
        # fsck.fat 4.2 reports every file of the full 4 GB as damaged, no matter what wrote it.
        mdel -i "$image" ::/large/file.bin
        fsck.fat -n "$image" ;;
    esac
}

expect_partitions() { # image, expected output of partition_test
    local found
    found=$("$build/partition_test" "$1")
    echo "found:    $found"
    echo "expected: $2 "
    [ "$found" = "$2 " ]
}

# The longest warning still has to fit on the screen: something critical of every kind, moved into a deep folder.
test_longest_warning() {
    local hard_drive=$images/longest-warning.img stick=$images/longest-warning-stick.img
    local name=Abcdefghij_Klmnopqrst_Uvwxyz_1234567 folder="" folders=() i
    for i in 1 2 3 4 5; do
        folder+=/$name$i
        folders+=("$folder/")
    done

    truncate -s 40M "$hard_drive" "$stick"
    "$tests/make_fatx.py" --hard-drive 32 "$hard_drive" /UDATA/ /TDATA/ /NKP11/ /XBMC4Gamers/ /Dashboard/ /Dash/ /XBMC/ \
        /evoxdash.xbe /Cerbios/ /x2config.ini /Backups/ /backup/
    "$tests/make_fatx.py" --hard-drive 32 "$stick" "${folders[@]}"

    timeout 60 "$build/ui_test" "$build/screenshots" E:="$hard_drive" USB1:="$stick" <<'SCRIPT'
# Opens the deepest folder on the right, marks everything on the left and is about to move it.
wait Right Down A Down A Down A Down A Down A Down A
Left A Down White Down Down Down Down Down Down A
White Down A shot:longest-warning warning B
Back A
closed
SCRIPT
}

test_critical_items() {
    local image=$images/critical-items.img
    truncate -s 40M "$image"
    "$tests/make_fatx.py" --hard-drive 32 "$image"
    "$build/critical_items_test" "$image"
}

# A program with a name, a version and the icon of the app.
program_version=7
make_program() { # file, name
    "$tests/make_program.py" "$1" "$2" 90000
    python3 "$tests/../tools/finish_program.py" "$1" "$program_version" "$tests/../icon/TitleImage.xbx"
}

test_program_info() {
    local image=$images/program-info.img
    make_program "$images/halo.xbe" Halo
    truncate -s 40M "$image"
    mkfs.fat -F 32 -s 1 "$image"
    mcopy -Q -i "$image" "$images/halo.xbe" ::/

    "$build/program_info_test" "$image" "$tests/../icon/TitleImage.xbx"
    [ "$(od -An -tu4 -j $((0x178 + 0xAC)) -N 4 "$images/halo.xbe" | tr -d ' ')" = "$program_version" ]
}

test_partitions() {
    local disk=$images/partitions.img

    # MBR with two primary and three logical partitions, some of them formatted.
    truncate -s 300M "$disk"
    sfdisk -q "$disk" <<< $'label: dos\n2048,40960,c\n43008,40960,7\n83968,,5\n86016,20480,6\n108544,20480,b\n131072,20480,83'
    mkfs.fat -F 32 -s 1 --offset 2048 "$disk" 20480 > /dev/null
    mkfs.fat -F 12 --offset 86016 "$disk" 10240 > /dev/null
    expect_partitions "$disk" "MBR 2048+40960:fat 43008+40960:unknown 86016+20480:fat 108544+20480:unknown 131072+20480:unknown"

    # GPT with an EFI system partition, which stays hidden, and a damaged first header.
    rm "$disk"; truncate -s 300M "$disk"
    sgdisk -n 1:2048:+20M -t 1:ef00 -n 2:43008:+50M -t 2:0700 -n 3:145408:+50M -t 3:0700 "$disk" > /dev/null
    expect_partitions "$disk" "GPT 43008+102400:unknown 145408+102400:unknown"
    dd if=/dev/zero of="$disk" bs=512 seek=1 count=1 conv=notrunc status=none
    expect_partitions "$disk" "GPT 43008+102400:unknown 145408+102400:unknown"

    # GPT boot stick that has nothing but an EFI system partition.
    rm "$disk"; truncate -s 100M "$disk"
    sgdisk -n 1:2048:+20M -t 1:ef00 "$disk" > /dev/null
    expect_partitions "$disk" "GPT 2048+40960:unknown"

    # GPT without any partitions.
    sgdisk -d 1 "$disk" > /dev/null
    expect_partitions "$disk" "GPT 0+204800:unknown"

    # Without a partition table.
    rm "$disk"; truncate -s 100M "$disk"
    expect_partitions "$disk" "no partitions 0+204800:unknown"
    mkfs.ntfs -q -F "$disk" > /dev/null 2>&1
    expect_partitions "$disk" "no partitions 0+204800:ntfs"

    # The start of an unknown file system: what is in the place of the table makes no sense.
    rm "$disk"; truncate -s 100M "$disk"
    printf '\x80\x01\x01\x00\x83\xfe\xff\xff\x00\x00\x00\xf0\x00\x00\x00\x01' | dd of="$disk" bs=1 seek=446 conv=notrunc status=none
    printf '\x55\xaa' | dd of="$disk" bs=1 seek=510 conv=notrunc status=none
    expect_partitions "$disk" "no partitions 0+204800:unknown"

    # An entire Xbox hard drive behind a USB adapter.
    rm "$disk"; truncate -s 10G "$disk"
    python3 - "$disk" <<< $'import pyfatx, sys\nassert pyfatx.fatx_disk_format(pyfatx.pyfatx_open_helper(), sys.argv[1].encode(), 512, 2, 32) == 0'
    expect_partitions "$disk" "Xbox 5633024+10000048:fatx 4609024+1024000:fatx 1024+1536000:fatx 1537024+1536000:fatx 3073024+1536000:fatx 15633072+5338448:fatx"
}

test_operations() { # name, mkfs command...
    local pc=$images/$1-a.img fatx=$images/$1-b.img
    truncate -s 40M "$pc" "$fatx"
    "${@:2}" "$pc"
    "$tests/make_fatx.py" --hard-drive 32 "$fatx"

    "$build/file_operation_test" "$pc" "$fatx"
    case $1 in
    fat32) fsck.fat -n "$pc" ;;
    exfat) fsck.exfat -n "$pc" ;;
    ntfs)  "$tests/check_ntfs.py" "$pc" ;;
    esac

    "$tests/check_fatx.py" "$fatx"
    "$build/file_operation_test" --removed-drive "$pc" "$fatx"
}

format_small_drive() { # image, file system, size
    truncate -s "$3" "$1"
    case $2 in
    fat16) mkfs.fat -F 16 -s 4 "$1" ;;
    fat32) mkfs.fat -F 32 -s 1 "$1" ;;
    exfat) mkfs.exfat "$1" ;;
    ntfs)  mkfs.ntfs -Q -F "$1" ;;
    fatx)  "$tests/make_fatx.py" --hard-drive 32 "$1" ;;
    memory-unit) "$tests/make_fatx.py" --memory-unit 4 "$1" ;;
    esac
}

check_small_drive() { # image, file system
    case $2 in
    fat*[0-9]) fsck.fat -n "$1" ;;
    exfat) fsck.exfat -n "$1" ;;
    ntfs)  "$tests/check_ntfs.py" "$1" ;;
    *)     "$tests/check_fatx.py" "$1" ;;
    esac
}

test_endurance() { # file system, another one, seed
    local first=$images/first.img second=$images/second.img
    format_small_drive "$first" "$1" 40M
    format_small_drive "$second" "$2" 40M

    "$build/endurance_test" "$first" "$second" 100 "$3"
    check_small_drive "$first" "$1"
    check_small_drive "$second" "$2"
}

# The files take a third of the drive. More would not do for NTFS: it goes on behind the last file that it has written,
# and a file that reaches the end of the drive is in two pieces.
test_fragmentation() { # file system
    local image=$images/drive.img
    format_small_drive "$image" "$1" 100M
    "$build/fragmentation_test" "$image"
    check_small_drive "$image" "$1"
}

test_damaged_names() { # mkfs command...
    local image=$images/damaged-names.img
    truncate -s 34M "$image"
    "$@" "$image"
    "$build/damaged_drive_test" --names "$image"
}

test_damaged_table() {
    local image=$images/damaged-table.img
    truncate -s 37M "$image"
    printf 'label: gpt\nstart=2048, size=70000\n' | sfdisk "$image"

    truncate -s 35000K "$image.partition"
    mkfs.fat -F 32 -s 1 "$image.partition"
    dd if="$image.partition" of="$image" bs=1M seek=1 conv=notrunc status=none

    "$build/damaged_drive_test" --table "$image"
}

test_damaged_boot_sector() {
    local image=$images/damaged-boot-sector.img
    truncate -s 20M "$image"
    mkfs.ntfs -Q -F "$image"
    "$build/damaged_drive_test" --boot-sector "$image"
}

# Files are replaced while the disk fails, or while nothing else fits onto it.
test_replacements() { # test, name, size, mkfs command...
    local image=$images/$2-$1.img
    truncate -s "$3" "$image"
    "${@:4}" "$image"
    "$build/replacement_test" "$1" "$image"
    [[ $1 = failures || $2 != ntfs* ]] || "$tests/check_ntfs.py" "$image"
}

test_scattered_replacement() {
    local image=$images/scattered-replacement.img
    format_ntfs "$image" 60M 4096
    "$tests/scatter_free_space.py" "$image" 5
    "$build/replacement_test" scattered "$image"
}

# The same on a large drive of which all but a little is taken.
test_large_replacement() {
    local image=$images/large-replacement.img available
    format_ntfs "$image" 17G 4096

    mount_ntfs "$image"
    touch "$image.mounted/filler"
    available=$(available_bytes "$image")
    unmount_ntfs "$image"
    ntfsfallocate -l "$((available - 40000000))" "$image" filler

    "$build/replacement_test" large-drive "$image"
    "$tests/check_ntfs.py" "$image"
}

# Plays the user interface with a script, which also leaves pictures of its screens behind.
test_ui() {
    local files=$images/ui-files stick=$images/ui-stick.img hard_drive=$images/ui-hard-drive.img
    local late_stick=$images/ui-late-stick.img system_drive=$images/ui-system-drive.img

    mkdir -p "$files/Games/data" "$images/ui-result"
    make_program "$files/Games/halo.xbe" "Halo: Combat Evolved"
    head -c 300000 /dev/urandom > "$files/Games/data/level.bin"
    echo hello > "$files/notes.txt"

    truncate -s 40M "$stick" "$hard_drive"
    mkfs.fat -F 32 -s 1 -n M_FAT32 "$stick"
    mcopy -s -Q -i "$stick" "$files"/* ::/
    "$tests/make_fatx.py" --hard-drive 32 "$hard_drive"

    truncate -s 40M "$system_drive"
    "$tests/make_fatx.py" --hard-drive 32 "$system_drive" /fonts/ /xboxdash.xbe /evoxdash.xbe \
        /xodash/ /xodash/about.txt /xodash/evoxdash.xbe

    # The one that is plugged in later has a partition table.
    truncate -s 40M "$late_stick"
    truncate -s 38M "$late_stick.partition"
    mkfs.ntfs -Q -F -L "Films and series, from 2024 onwards" -p 2048 "$late_stick.partition"
    sgdisk -n 1:2048:+38M -t 1:0700 "$late_stick"
    dd if="$late_stick.partition" of="$late_stick" bs=1M seek=1 conv=notrunc status=none

    timeout 60 "$build/ui_test" "$build/screenshots" E:="$hard_drive" USB1:="$stick" +USB2:="$late_stick" \
        +USB3:="$late_stick.partition" +C:="$system_drive" < "$tests/ui_test.script"

    fsck.fat -n "$stick"
    mcopy -s -Q -i "$stick" ::/ "$images/ui-result/"

    mv "$files/Games" "$files/Gam"
    mkdir "$files/q w"
    diff -r "$files" "$images/ui-result"
}

# Edits texts on several drives.
test_text_editor() {
    local files=$images/editor-files drive hard_drive=$images/editor-hard-drive.img
    mkdir -p "$files" "$images/editor-result"

    printf 'line %d = value\r\n' {1..40} | head -c -2 > "$files/settings.ini"
    printf '%s\n' "$(printf 'begin       '; printf 'word%d ' {1..60})" short > "$files/long.txt"
    printf '<menu>\n\t<item />\n</menu>\n' > "$files/menu.xml"
    printf 'AVCheck = True\n' > "$files/cerbios.ini"
    printf '<?xml version="1.0" encoding="ISO-8859-1"?>\n<a></a>\n' > "$files/latin.xml"
    printf '"url": "?encoding=latin1"\n' > "$files/link.json"
    printf 'GIF89a\0\0' > "$files/picture.bin"
    yes "$(printf 'x%.0s' {1..63})" | head -c 1048576 > "$files/full.cfg" || true
    head -c 1100000 /dev/zero | tr '\0' x > "$files/large.txt"

    for drive in 1 2 3; do
        truncate -s 40M "$images/editor-$drive.img"
        mkfs.fat -F 32 -s 1 "$images/editor-$drive.img"
        mcopy -Q -i "$images/editor-$drive.img" "$files"/* ::/
    done

    truncate -s 40M "$hard_drive"
    "$tests/make_fatx.py" --hard-drive 32 "$hard_drive" /Cerbios/ /Cerbios/cerbios.ini /Cerbios/readme.txt /a+b.ini

    export pc_drive=$images/editor-3.img # for change_on_pc.sh
    PATH=$tests:$PATH timeout 60 "$build/ui_test" "$build/screenshots" E:="$hard_drive" USB1:="$images/editor-1.img" \
        USB2:="$images/editor-2.img" +USB3:="$pc_drive" < "$tests/text_editor_test.script"

    fsck.fat -n "$images/editor-1.img"
    mcopy -Q -i "$images/editor-1.img" ::/ "$images/editor-result/"

    { printf 'line 1 = o\r\nline 1 = on\r\n\r\nline 2 = value\r\n'
      printf 'line %d = value\r\n' {2..38} 40 39 | head -c -2; } > "$files/settings.ini"
    { printf '\t#\t'; head -n 1 "$files/long.txt"; printf 'short\351\351\n'; } > "$images/editor-long.txt"
    mv "$images/editor-long.txt" "$files/long.txt"
    printf '<menu>\n\303\211<item />\n</menu>\n' > "$files/menu.xml"
    printf 'AVCheck = \n' > "$files/cerbios.ini"
    printf '<?xml version="1.0" encoding="ISO-8859-1"?>\n<a></a>\351\n' > "$files/latin.xml"
    printf '"url": "?encoding=latin1"\303\251\n' > "$files/link.json"

    diff -r "$files" "$images/editor-result"
}

# NTFS needs one more step after saving, or else a drive that is pulled out counts as damaged.
test_text_editor_ntfs() {
    local drive=$images/editor-ntfs.img hard_drive=$images/editor-hard-drive.img
    printf 'line 1 = value\r\n' > "$images/settings.ini"
    truncate -s 40M "$drive" "$hard_drive"
    mkfs.ntfs -Q -F "$drive"
    ntfscp "$drive" "$images/settings.ini" settings.ini
    "$tests/make_fatx.py" --hard-drive 32 "$hard_drive"

    export pc_drive=$drive # for change_on_pc.sh
    PATH=$tests:$PATH timeout 60 "$build/ui_test" "$build/screenshots" E:="$hard_drive" +USB1:="$drive" <<'SCRIPT'
wait quiet plug:USB1: ready:USB1: Down A Down A
# The text gets to the drive, but not that everything is in order. So the drive has to be repaired before anything else.
A X Start pull:USB1::19 White Up A title:Cannot_save_file A
unplug:USB1: plug:USB1: ready:USB1: size:15:USB1:/settings.ini
A X Start White Up A title:Cannot_save_file text:Not_ejected_safely:_check_and_eject_it_in_Windows._Then A
unplug:USB1: pc:repair plug:USB1: ready:USB1: White Up A size:14:USB1:/settings.ini
# After an error in the middle of saving, nothing more can be written until that.
A X Start fail:USB1::8 White Up A title:Cannot_save_file text:Drive_read_or_write_error._Check_and_eject_the_drive_in shot:editor-ntfs-error A
unplug:USB1: pc:repair plug:USB1: White Up A title:Cannot_save_file text:Drive_is_not_ready_yet._If_the_file_is_missing_on_the_drive,_its A
ready:USB1: White Up A size:13:USB1:/settings.ini
A X Start White Up A size:12:USB1:/settings.ini unplug:USB1: Back Back A closed
SCRIPT

    "$tests/check_ntfs.py" "$drive"
}

# Saves as the text editor does, while the disk fails, is pulled out, loses its power or is full.
test_text_files() { # name, size, mkfs command...
    local situation image items=()
    [ "$1" != fatx ] || items=(/a+b.ini) # the app can list this name, but not create it
    for situation in "" full-drive; do
        image=$images/text-$1$situation.img
        truncate -s "$2" "$image"
        "${@:3}" "$image" "${items[@]}"
        "$build/text_file_test" $situation "$image"
    done
}

# ---- Formatting -------------------------------------------------------------

# Kinds of disks that are formatted. Computers must not recognize anything of them afterwards.
fill_with_random() { shred -n 1 "$1"; }
fill_with_ext4() { mkfs.ext4 -q -F "$1"; }
fill_with_ntfs() { mkfs.ntfs -Q -F "$1"; }
fill_with_xbox() { "$tests/make_fatx.py" --hard-drive 32 "$1" /UDATA/; }

fill_with_gpt() { # a small partition in front of the place where the new one begins, and two behind it
    sgdisk -a 1 -n 1:64:+500K -n 2:4096:+20M -n 3:0:0 "$1"
    truncate -s 20M "$1.old"
    mkfs.ext4 -q -F "$1.old"
    dd if="$1.old" of="$1" bs=1M seek=2 conv=notrunc status=none
    dd if="$1.old" of="$1" bs=1M seek=22 conv=notrunc status=none
}

blkid_value() { # TYPE, PTTYPE, VERSION or LABEL, device
    blkid -p -s "$1" -o value "$2"
}

test_formatting() { # size, FAT32 or exFAT, name of the drive, [what is on it before]
    local image=$images/drive.img format=$2 label=$3 before=${4:-}
    truncate -s "$1" "$image"
    [ -z "$before" ] || "fill_with_$before" "$image"

    local table start length
    read -r table start length < <("$build/format_test" "$image" "$format" "$label" "$sector_size")

    # The disk: only a partition table, which is in order.
    local disk partition
    disk=$(losetup --find --show --read-only --sector-size "$sector_size" "$image")
    [ -z "$(blkid_value TYPE "$disk")" ]

    if [ "$table" = MBR ]; then
        [ "$(blkid_value PTTYPE "$disk")" = dos ]
        sfdisk --verify "$disk"
    else
        [ "$(blkid_value PTTYPE "$disk")" = gpt ]
        sgdisk -v "$disk" | tee "$image.table"
        grep -q "No problems found" "$image.table"
    fi

    losetup -d "$disk"

    # The partition: one file system with the right name. A second one would make blkid fail.
    partition=$(losetup --find --show --read-only --sector-size "$sector_size" -o "$start" --sizelimit "$length" "$image")
    if [ "$format" = FAT32 ]; then
        [ "$(blkid_value VERSION "$partition")" = FAT32 ]
        fsck.fat -n "$partition"
        [ "$(od -An -tu4 -j 28 -N 4 "$partition" | tr -d ' ')" = $((start / sector_size)) ]
    else
        [ "$(blkid_value TYPE "$partition")" = exfat ]
        fsck.exfat -n "$partition"
    fi

    [ "$(blkid_value LABEL "$partition")" = "$label" ]
    losetup -d "$partition"

    # It can be used. That needs some space, and takes too long to try with all sizes.
    if [ "$length" -gt 30000000 ] && [ "$length" -lt 400000000 ]; then
        dd if="$image" of="$image.partition" bs=1M skip=$((start / 1024 / 1024)) count=$((length / 1024 / 1024)) conv=sparse status=none
        "$build/volume_test" "$image.partition" "$format" "$sector_size"
        if [ "$format" = FAT32 ]; then
            check_fat "$image.partition"
        elif [ "$sector_size" = 512 ]; then
            check_exfat "$image.partition"
        fi
    fi
}

# Formats a stick with the screens that the user sees. The other disks have the longest warnings, which still have to fit.
test_format_screens() {
    local hard_drive=$images/format-hard-drive.img stick=$images/format-stick.img xbox=$images/format-xbox.img
    local many=$images/format-many.img blank=$images/format-blank.img small=$images/format-small.img partition=$images/format-partition.img start i name

    truncate -s 40M "$hard_drive" "$stick" "$partition" "$blank"
    "$tests/make_fatx.py" --hard-drive 32 "$hard_drive"
    mkfs.fat -F 32 -s 1 -n M_FAT32 "$stick"
    mmd -i "$stick" ::/Games "::/Music from the year 2004" ::/Saves ::/Videos

    fill_with_random "$blank"
    truncate -s 20M "$small"

    name=Abcdefghij_Klmnopqrst_Uvwxyz_1234567890
    truncate -s 32M "$xbox"
    "$tests/make_fatx.py" --hard-drive 32 "$xbox" /UDATA/ /TDATA/ /$name/ /Backups/
    "$tests/repeat_xbox_partition.py" "$xbox" 6

    truncate -s 300M "$many"
    {
        echo "label: dos"
        echo "start=2048,   size=80000, type=c"
        echo "start=90000,  size=80000, type=83"
        echo "start=180000, size=80000, type=c"
        echo "start=270000, type=5"
        echo "start=272048, size=80000, type=c"
        echo "start=362048, size=80000, type=c"
        echo "start=452048, size=80000, type=83"
    } | sfdisk "$many"

    i=0
    for start in 2048 180000 272048 362048; do
        i=$((i + 1))
        truncate -s 0 "$partition"
        truncate -s 40000K "$partition"
        mkfs.fat -F 32 -s 1 -n "WWWWWWWWWW$i" "$partition"
        mmd -i "$partition" "::/Wide $name WWWWWW" ::/Short "::/WWWWWWWWWWWWWWWWWWWWWWWWWWWWWW.txt" ::/a ::/b
        dd if="$partition" of="$many" bs=512 seek="$start" conv=notrunc status=none
    done

    timeout 100 "$build/ui_test" "$build/screenshots" E:="$hard_drive" USB1:="$stick" +USB2:="$xbox" +USB3:="$many" \
        +USB4:="$blank" +USB5:="$small" < "$tests/format_test.script"

    [ "$(mlabel -s -i "$many@@1M" ::)" = " Volume label is WWWWWWWWWW4" ]
}

# File systems that span the whole disk do not need a partition table. They must be gone as soon as anything is erased.
test_canceled_formatting() {
    local kind moment image=$images/canceled-formatting.img
    truncate -s 40M "$image.ext4" "$image.iso"
    fill_with_ext4 "$image.ext4"
    printf '\001CD001\001' | dd of="$image.iso" bs=2048 seek=16 conv=notrunc status=none # as on a boot stick
    for kind in ext4 iso; do
        blkid -p "$image.$kind"
        [ -n "$(blkid_value TYPE "$image.$kind")" ]

        for moment in {1..30}; do
            cp --sparse=always "$image.$kind" "$image"
            "$build/format_test" --cancel "$image" exFAT "$moment"
            [ -z "$(blkid_value TYPE "$image")" ] || return 1
        done
    done
}

test_failed_formatting() { # FAT32 or exFAT
    local image=$images/failed-formatting-$1.img
    truncate -s 40M "$image"
    echo "start=2048, type=c" | sfdisk "$image"

    truncate -s 39M "$image.partition"
    mkfs.fat -F 32 -s 1 "$image.partition"
    head -c 200000 /dev/zero | tr '\0' k > "$image.kept"
    mcopy -i "$image.partition" "$image.kept" ::/kept.txt
    dd if="$image.partition" of="$image" bs=1M seek=1 conv=notrunc status=none

    "$build/format_test" --failures "$image" "$1"
}

names=() # of the jobs

start() { # name, command...
    while [ "$(jobs -rp | wc -l)" -ge "$(nproc)" ]; do sleep 0.1; done

    names+=("$1")
    mkdir "$images/$1"
    ( log=$images/$1.log images=$images/$1 # each job has its own folder, whose space the next ones need
      exec > "$log" 2>&1
      "${@:2}"
      rm -r "$images" ) & # so the folder of a job that fails is still there at the end
}

start block-cache "$build/block_cache_test"
start partitions  test_partitions
start buttons     "$build/button_reader_test"
start ui          test_ui
start longest-warning test_longest_warning
start critical-items test_critical_items
start program-info test_program_info
start memory      "$build/memory_test"
start television  "$build/television_test"
start drive-manager  timeout 100 "$build/drive_manager_test" # waits for another thread

start operations-fat32 test_operations fat32 mkfs.fat -F 32 -s 1
start operations-exfat test_operations exfat mkfs.exfat
start operations-ntfs  test_operations ntfs mkfs.ntfs -Q -F

start damaged-names-fat16 test_damaged_names mkfs.fat -F 16 -s 4
start damaged-names-fat32 test_damaged_names mkfs.fat -F 32 -s 1
start damaged-names-exfat test_damaged_names mkfs.exfat
start damaged-names-ntfs  test_damaged_names mkfs.ntfs -Q -F
start damaged-names-fatx  test_damaged_names "$tests/make_fatx.py" --hard-drive 32
start damaged-table       test_damaged_table
start damaged-boot-sector test_damaged_boot_sector

start endurance-fat32-ntfs  test_endurance fat32 ntfs 1
start endurance-exfat-fatx  test_endurance exfat fatx 2
start endurance-ntfs-exfat  test_endurance ntfs exfat 3
start endurance-fatx-fat16  test_endurance fatx fat16 4
start endurance-memory-unit test_endurance memory-unit fat32 5

start fragmentation-fat16 test_fragmentation fat16
start fragmentation-fat32 test_fragmentation fat32
start fragmentation-exfat test_fragmentation exfat
start fragmentation-ntfs  test_fragmentation ntfs
start fragmentation-fatx  test_fragmentation fatx
start fragmentation-memory-unit test_fragmentation memory-unit

start last-cluster-fat16 test_last_cluster mkfs.fat -F 16 -s 1
start last-cluster-exfat test_last_cluster mkfs.exfat -c 4K
start last-cluster-fatx  test_last_cluster "$tests/make_fatx.py" --memory-unit 1

start failures-fat12       test_replacements failures fat12 4M mkfs.fat -F 12 -s 8
start failures-fat16       test_replacements failures fat16 10M mkfs.fat -F 16 -s 1
start failures-fat32       test_replacements failures fat32 34M mkfs.fat -F 32 -s 1
start failures-exfat       test_replacements failures exfat 8M mkfs.exfat
start failures-ntfs        test_replacements failures ntfs 8M mkfs.ntfs -Q -F
start failures-fatx        test_replacements failures fatx 8M "$tests/make_fatx.py" --hard-drive 32
start failures-memory-unit test_replacements failures memory-unit 8M "$tests/make_fatx.py" --memory-unit 4

start growing-folder-fat16     test_replacements growing-folder fat16 10M mkfs.fat -F 16 -s 1
start growing-folder-fat32     test_replacements growing-folder fat32 34M mkfs.fat -F 32 -s 1
start growing-folder-exfat     test_replacements growing-folder exfat 8M mkfs.exfat
start growing-folder-exfat-512 test_replacements growing-folder exfat-512 8M mkfs.exfat -c 512
start growing-folder-fatx      test_replacements growing-folder fatx 8M "$tests/make_fatx.py" --hard-drive 32
start growing-broken-folder     test_replacements growing-broken-folder exfat 8M mkfs.exfat
start growing-broken-folder-512 test_replacements growing-broken-folder exfat-512 8M mkfs.exfat -c 512
start growing-root-fat32       test_replacements growing-root fat32 34M mkfs.fat -F 32 -s 1
start growing-root-exfat       test_replacements growing-root exfat 8M mkfs.exfat

start full-folder-fat16 test_replacements full-folder fat16 10M mkfs.fat -F 16 -s 1
start full-folder-fatx  test_replacements full-folder fatx 100M "$tests/make_fatx.py" --hard-drive 32
start full-drive-ntfs      test_replacements full-drive ntfs 20M mkfs.ntfs -Q -F
start full-drive-exfat     test_replacements full-drive exfat 20M mkfs.exfat
start full-drive-large     test_large_replacement
start full-drive-scattered test_scattered_replacement
start full-both-fat32  test_replacements full-both fat32 34M mkfs.fat -F 32 -s 1
start full-both-exfat  test_replacements full-both exfat 20M mkfs.exfat
start full-both-fatx   test_replacements full-both fatx 20M "$tests/make_fatx.py" --hard-drive 32

start format-limits   "$build/format_test" --limits
start format-names    "$build/format_test" --names
start format-forged   "$build/format_test" --forged
start format-old-xbox "$build/format_test" --old-xbox

start text-document    "$build/text_document_test"
start text-editor      test_text_editor
start text-editor-ntfs test_text_editor_ntfs
start text-files-fat16 test_text_files fat16 20M mkfs.fat -F 16
start text-files-fat32 test_text_files fat32 34M mkfs.fat -F 32 -s 1
start text-files-exfat test_text_files exfat 8M mkfs.exfat
start text-files-ntfs  test_text_files ntfs 8M mkfs.ntfs -Q -F
start text-files-fatx test_text_files fatx 8M "$tests/make_fatx.py" --hard-drive 32

start format-screens   test_format_screens
start format-canceled test_canceled_formatting
start format-failures-fat32 test_failed_formatting FAT32
start format-failures-exfat test_failed_formatting exFAT

start format-fat32-37m   test_formatting 37M FAT32 "SMALLEST"
start format-fat32-100m  test_formatting 100M FAT32 "MY DRIVE" gpt
start format-fat32-300m  test_formatting 300M FAT32 "A" random
start format-fat32-8g    test_formatting 8017M FAT32 "ELEVEN CHAR" ext4
start format-fat32-64g   test_formatting 64G FAT32 "64 GB" ntfs
start format-fat32-1t    test_formatting 1000204886016 FAT32 "1 TB"
start format-fat32-2t    test_formatting 2047G FAT32 "LARGEST"
sector_size=4096 start format-fat32-4kn test_formatting 276M FAT32 "4KN"

start format-exfat-6m    test_formatting 6M exFAT "Smallest"
start format-exfat-100m  test_formatting 100M exFAT "Mein Stück" ext4
start format-exfat-300m  test_formatting 300M exFAT "Мой Диск" gpt
start format-exfat-xbox  test_formatting 200M exFAT "GAMES 😀" xbox
start format-exfat-64g   test_formatting 64G exFAT "64 GB" ntfs
start format-exfat-2t    test_formatting 2T exFAT "GPT or not"
start format-exfat-5t    test_formatting 5T exFAT "한국어 드라이브"
sector_size=4096 start format-exfat-4kn test_formatting 34M exFAT "4KN"
sector_size=4096 start format-exfat-4kn-9t test_formatting 9T exFAT "4KN large"

start fat12       test_fat 30M FAT12 -F 12 -s 16
start fat16       test_fat 100M FAT16 -F 16
start fat32       test_fat 80M FAT32 -F 32 -s 1
start fat32-32k   test_fat 2200M FAT32 -F 32 -s 64
sector_size=4096 start fat32-4kn test_fat 300M FAT32 -F 32 -S 4096 -s 1
start exfat       test_exfat 64M -c 4K
start exfat-128k  test_exfat 256M -c 128K

start fatx16      test_fatx 64M --hard-drive 32
start fatx16-4k   test_fatx 100M --hard-drive 8
start fatx32      test_fatx 1100M --hard-drive 32
start memory-unit-32mb test_fatx 32M --memory-unit 4
start memory-unit-64mb test_fatx 64M --memory-unit 4
start memory-unit-1m   test_fatx 1600M --memory-unit 256

start ntfs-512    test_ntfs 100M 512
start ntfs        test_ntfs 100M 4096
start ntfs-64k    test_ntfs 100M 65536
start ntfs-2m     test_ntfs 1500M 2097152
sector_size=4096 start ntfs-4kn test_ntfs 100M 4096

start ntfs-unfinished test_unfinished_ntfs
start ntfs-every-step      test_every_step_ntfs log 8M 4096
start ntfs-every-step-full test_every_step_ntfs log-full 1200K 512
start ntfs-special    test_special_ntfs
start ntfs-streams    test_ntfs_streams
start ntfs-full       test_full_ntfs 4096
start ntfs-full-512   test_full_ntfs 512
start ntfs-fragments  test_fragmented_ntfs
start ntfs-scattered  test_scattered_ntfs scattered 64G 4096 40000
start ntfs-distant    test_scattered_ntfs distant 5G 512 100 8388608
start ntfs-pieces     test_scattered_ntfs pieces 15G 4096 8

start ntfs-random     test_random_ntfs random 40M 4096 1 2 3 4
start ntfs-random-1k  test_random_ntfs random 40M 1024 5 6 7 8
start ntfs-random-64k test_random_ntfs random 40M 65536 9 10 11 12
start ntfs-random-full     test_random_ntfs random-full 20M 4096 13 14 15
start ntfs-random-full-512 test_random_ntfs random-full 6M 512 16 17 18
start ntfs-random-full-64k test_random_ntfs random-full 60M 65536 19 20 21
start ntfs-random-full-512k test_random_ntfs random-full 100M 524288 22 23

# Capacities as they are sold, with the cluster sizes that Windows picks.
start 2gb-fat16   test_size 2000000000 FAT16 mkfs.fat -F 16 -s 64
start 4gb-fat16   test_size 4000000000 FAT16 mkfs.fat -F 16 -s 128
start 4gb-fat32   test_size 4000000000 FAT32 mkfs.fat -F 32 -s 8
start 8gb-fat32   test_size 8000000000 FAT32 mkfs.fat -F 32 -s 8
start 16gb-fat32  test_size 16000000000 FAT32 mkfs.fat -F 32 -s 16
start 32gb-fat32  test_size 32000000000 FAT32 mkfs.fat -F 32 -s 32
start 128gb-fat32 test_size 128000000000 FAT32 mkfs.fat -F 32 -s 64
start 2tb-fat32   test_size 2199023254528 FAT32 mkfs.fat -F 32 -s 128

start 32gb-exfat  test_size 32000000000 exFAT mkfs.exfat -c 32K
start 64gb-exfat  test_size 64000000000 exFAT mkfs.exfat -c 128K
start 256gb-exfat test_size 256000000000 exFAT mkfs.exfat -c 128K
start 2tb-exfat   test_size 2000000000000 exFAT mkfs.exfat -c 512K
start 4tb-exfat   test_size 4000000000000 exFAT mkfs.exfat -c 1M

start 2gb-ntfs    test_size 2000000000 NTFS mkfs.ntfs -Q -F -c 4096
start 4gb-ntfs    test_size 4000000000 NTFS mkfs.ntfs -Q -F -c 4096
start 16gb-ntfs   test_size 16000000000 NTFS mkfs.ntfs -Q -F -c 4096
start 64gb-ntfs   test_size 64000000000 NTFS mkfs.ntfs -Q -F -c 65536
start 256gb-ntfs  test_size 256000000000 NTFS mkfs.ntfs -Q -F -c 4096
start 1tb-ntfs    test_size 1000000000000 NTFS mkfs.ntfs -Q -F -c 4096
start 4tb-ntfs    test_size 4000000000000 NTFS mkfs.ntfs -Q -F -c 4096

start 2gb-fatx  test_size 2000000000 FATX "$tests/make_fatx.py" --hard-drive 32
start 16gb-fatx test_size 16000000000 FATX "$tests/make_fatx.py" --hard-drive 64
start 64gb-fatx test_size 64000000000 FATX "$tests/make_fatx.py" --hard-drive 128
start 1tb-fatx  test_size 1000000000000 FATX "$tests/make_fatx.py" --hard-drive 256
start 2tb-fatx  test_size 2000000000000 FATX "$tests/make_fatx.py" --hard-drive 1024
start 4gb-memory-unit  test_size 3999997952 FATX "$tests/make_fatx.py" --memory-unit 4
start 64gb-memory-unit test_size 64000000000 FATX "$tests/make_fatx.py" --memory-unit 128

wait # not for each process by its number, which Linux may have given to another one in the meantime

failed=0
for name in "${names[@]}"; do
    if [ -e "$images/$name" ]; then
        echo "FAILED: $name"
        tail -n 15 "$images/$name.log"
        failed=1
    else
        echo "passed: $name"
    fi
done

exit $failed

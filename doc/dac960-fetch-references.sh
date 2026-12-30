#!/bin/sh
# Re-download the DAC960 reference material listed in dac960-research.md.
# Usage: dac960-fetch-references.sh <empty-output-directory>
set -eu
out="${1:?output directory}"
mkdir -p "$out" && cd "$out"
get() { [ -f "$(basename "$1")" ] || curl -fsSL --retry 3 -O "$1"; }
A=https://www.ardent-tool.com
for f in RAID/daccf471.exe RAID/dacmcam1.exe RAID/dacupgd2-exe.zip \
         RAID/DAC960_W95.ZIP RAID/10l9849.exe RAID/10l9849.txt \
         RAID/raiddcdb.com RAID/Passplay.html RAID/Cheetah.html \
         disks/4227110.zip disks/4227111.zip disks/raid161a.zip \
         disks/raid162a.zip disks/raid163a.zip disks/raid199a.zip \
         adapters/adf/@8f6c.adf adapters/adf/@8fbb.adf; do
    get "$A/$f"
done
I=https://archive.org/download
get "$I/dell-r18454/XLR-238.zip"
get "$I/manualzilla-id-5910560/5910560.pdf"
get "$I/manualzilla-id-5910560/5910560_djvu.txt"
get "$I/mylex-solutions-software-kit-3.03-800106-00-08p4072-2000/Mylex-Solutions-Software-Kit-3.03-800106-00-08P4072-2000.iso"
R=https://raw.githubusercontent.com
mkdir -p src && cd src
for u in torvalds/linux/v4.18/drivers/block/DAC960.c \
         torvalds/linux/v4.18/drivers/block/DAC960.h \
         torvalds/linux/v6.6/drivers/scsi/myrb.c \
         torvalds/linux/v6.6/drivers/scsi/myrb.h \
         freebsd/freebsd-src/main/sys/dev/mlx/mlx.c \
         freebsd/freebsd-src/main/sys/dev/mlx/mlxreg.h \
         NetBSD/src/trunk/sys/dev/ic/mlxreg.h \
         NetBSD/src/trunk/sys/dev/eisa/mlx_eisa.c \
         NetBSD/src/trunk/sys/dev/pci/mlx_pci.c; do
    curl -fsSL --retry 3 -o "$(echo "$u" | cut -d/ -f1)_$(basename "$u")" "$R/$u"
done

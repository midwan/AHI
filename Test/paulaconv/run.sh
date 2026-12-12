#!/bin/bash
# Build paula.audio with and without USE_MOVEP, boot each on an emulated
# 68000 in WinUAE, capture what every conversion routine writes to chip
# RAM, and check the captures. See README.
#
# usage: run.sh WORKDIR AHIUSR_LHA KICKSTART_ROM [WINUAE]
#   WORKDIR        scratch directory for builds, drives and results
#   AHIUSR_LHA     ahiusr_4.18.lha (supplies ahi.device.000 and PAULA)
#   KICKSTART_ROM  a 68000 Kickstart 2.04 or later (2.05 A600HD tested)
#   WINUAE         WinUAE for Linux binary or AppImage (default: winuae)
#
# Needs on PATH: vasmm68k_mot, vlink, m68k-amigaos-gcc (libnix), lha.
# iffparse.library (V37+) must be supplied in WORKDIR/Libs before running;
# Kickstart 2.x and 3.x keep it on disk.
set -e
work=$(realpath -m "$1"); lha_file=$(realpath "$2"); rom=$(realpath "$3")
winuae=${4:-winuae}
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/../.." && pwd)
mkdir -p "$work"
[ -f "$work/Libs/iffparse.library" ] || {
  echo "put iffparse.library in $work/Libs first"; exit 1; }

# The assembler include for the driver's own LVOs, from the SFD bias.
mkdir -p "$work/inc/lvo"
n=0
for f in AllocAudio FreeAudio Disable Enable Start Update Stop SetVol SetFreq \
         SetSound SetEffect LoadSound UnloadSound GetAttr HardwareControl; do
  printf '_LVOAHIsub_%s\tEQU\t%d\n' $f $((-30 - 6 * n))
  n=$((n + 1))
done > "$work/inc/lvo/ahi_sub_lib.i"
ndk=$(dirname "$(dirname "$(command -v m68k-amigaos-gcc)")")/m68k-amigaos/ndk-include
inc=(-I"$src/Drivers/Paula" -I"$work/inc" -I"$src/Include/Asm" -I"$ndk")

asm() { vasmm68k_mot -phxass -Fhunk -m68000 -quiet -nowarn=62 "${inc[@]}" "$@"; }
asm -o "$work/base.o" -L "$work/list_base.txt" "$src/Drivers/Paula/paula_audio.a"
asm -DUSE_MOVEP=1 -o "$work/movep.o" -L "$work/list_movep.txt" \
    "$src/Drivers/Paula/paula_audio.a"
for v in base movep; do vlink -bamigahunk -s -o "$work/paula_$v.audio" "$work/$v.o"; done
vasmm68k_mot -phxass -Fbin -quiet "${inc[@]}" -o "$work/TESTPAULA" "$here/testmodes.a"

cflags=(-m68000 -Os -noixemul -Wall -Wno-pointer-sign
        -Wno-incompatible-pointer-types -Wno-int-conversion)
m68k-amigaos-gcc "${cflags[@]}" -I"$src/Include/C" -o "$work/paulaconv" "$here/paulaconv.c"
m68k-amigaos-gcc "${cflags[@]}" -o "$work/envassign" "$here/envassign.c"

rm -rf "$work/ahiusr"; mkdir -p "$work/ahiusr"
(cd "$work/ahiusr" && lha xq "$lha_file")
devs="$work/ahiusr/AHI/User/Devs"

# 0x20020 and 0x20021 come from TESTPAULA: HiFi 14-bit without the
# calibration table, the only way to reach SoftInt_14bitMH and _14bitSH.
modes="0x20009 0x2000B 0x20010 0x20012 0x20003 0x20005 0x20020 0x20021 0x2000E 0x2000F"
for v in base movep; do
  hd="$work/hd_$v"
  rm -rf "$hd"; mkdir -p "$hd/Devs/AHI" "$hd/Devs/AudioModes" "$hd/S" "$hd/Libs" "$hd/results"
  cp "$devs/ahi.device.000" "$hd/Devs/ahi.device"
  cp "$devs/AudioModes/PAULA" "$work/TESTPAULA" "$hd/Devs/AudioModes/"
  cp "$work/paula_$v.audio" "$hd/Devs/AHI/paula.audio"
  cp "$work/Libs/iffparse.library" "$hd/Libs/"
  cp "$work/paulaconv" "$work/envassign" "$hd/"
  {
    echo "SYS:envassign"
    for m in $modes; do
      echo "SYS:paulaconv >SYS:results/$m.txt $m 20000 SYS:results/$m.bin"
    done
    echo 'Echo >SYS:results/DONE "done"'
  } > "$hd/S/startup-sequence"
  cat > "$work/$v.uae" <<EOF
config_description=paula conversion test ($v)
use_gui=no
kickstart_rom_file=$rom
chipset=ecs_agnus
chipmem_size=4
bogomem_size=0
fastmem_size=0
cpu_type=68000
cpu_model=68000
cpu_speed=real
cpu_compatible=true
cpu_cycle_exact=true
cpu_memory_cycle_exact=true
blitter_cycle_exact=true
cycle_exact=true
ntsc=false
sound_output=exact
floppy0type=-1
nr_floppies=0
filesystem2=rw,DH0:System:$hd,0
EOF

  # Run in its own session and stop only that process group.
  setsid "$winuae" -f "$work/$v.uae" > "$work/uae_$v.log" 2>&1 < /dev/null &
  pid=$!
  for ((t = 0; t < 600; t += 2)); do
    [ -e "$hd/results/DONE" ] && break
    kill -0 $pid 2> /dev/null || break
    sleep 2
  done
  sleep 1
  kill -TERM -- -$pid 2> /dev/null || true
  sleep 2
  kill -KILL -- -$pid 2> /dev/null || true
  [ -e "$hd/results/DONE" ] || { echo "$v: guest run did not finish"; exit 1; }
done

status=0
for v in base movep; do
  echo "== $v"
  python3 -I "$here/routines.py" "$work/list_$v.txt" "$work/hd_$v/results"
  python3 -I "$here/check_conv.py" "$work/hd_$v/results/"*.bin || status=1
done
for m in $modes; do
  python3 -I "$here/check_conv.py" --same "$work/hd_base/results/$m.bin" \
    "$work/hd_movep/results/$m.bin" || status=1
done
exit $status

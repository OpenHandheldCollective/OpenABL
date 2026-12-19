#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026-present Open Handheld Collective
#   https://github.com/OpenHandheldCollective
# Builds the ABL with the menu program for one or more chipsets:
#
#   ./build.sh <chipset...|all> [--clean]
#
# Needs git and Docker. The sources are fetched by Scripts/fetch.sh; the
# program (Makefile) and the ABL (Scripts/abl.sh) are built in the tianocore
# container. Images go to build/out/abl_signed-<CHIPSET>.elf, the full log
# to build/abl-build.log.
set -euo pipefail
cd "$(dirname "$0")"

# The firmware version, MAJOR.MINOR: the menu, the ABL, fastboot and the
# ESRT all report it.
VERSION=$(cat VERSION)
[[ $VERSION =~ ^[0-9]+\.[0-9]+$ ]] || { echo "VERSION must be MAJOR.MINOR, not '$VERSION'" >&2; exit 1; }

IMAGE=ghcr.io/tianocore/containers/fedora-40-dev:latest
# The ABL tree's path in the container; its build cache stores this path.
WORKSPACE=/workspaces/LinuxLoader

# Per-chipset settings, as in Qualcomm's make_abl.sh, from each SoC's
# Chipset, AblSign and Abl flags in Core/Soc.c's table: signing version,
# protected VM firmware, whether XBL has the kernel protocol (SDM845's
# doesn't), whether to bundle edk2's USB host stack (where XBL has none),
# and extra ABL make parameters. One "chipset|sign|flags" line per chipset.
SOCS=$(awk '
  /mSocs\[\] = \{/ { table = 1; next }
  table && /^};/ { table = 0 }
  !table { next }
  /^  \{/ { chip = ""; sign = 0; flags = ""; next }
  /\.Chipset *=/ { split($0, q, "\""); chip = q[2] }
  /\.AblSign *=/ { sign = $0; gsub(/[^0-9]/, "", sign) }
  {
    line = $0
    while (match(line, /SOC_ABL_[A-Z0-9_]+/)) {
      flags = flags (flags == "" ? "" : " ") substr(line, RSTART, RLENGTH)
      line = substr(line, RSTART + RLENGTH)
    }
  }
  /^  \},/ {
    if (chip == "") { print "a SoC in Core/Soc.c has no Chipset" > "/dev/stderr"; exit 1 }
    settings = sign "|" flags
    if (chip in seen && seen[chip] != settings) {
      print "the " chip " SoCs in Core/Soc.c have different ABL settings" > "/dev/stderr"; exit 1
    }
    if (!(chip in seen)) print chip "|" settings
    seen[chip] = settings
  }
' Core/Soc.c) || exit 1
CHIPSETS=$(echo "$SOCS" | cut -d'|' -f1 | LC_ALL=C sort | tr '\n' ' ' | sed 's/ $//')

usage() {
  echo "usage: ./build.sh <chipset...|all> [--clean]" >&2
  echo "chipsets: $CHIPSETS" >&2
  exit 1
}

# Sets SIGN, PVMFW, KERNEL_PROTOCOL, BUNDLED_USB and ABL_EXTRA for chipset
# $1.
chipset() {
  local line sign flags flag
  SIGN=-v7 PVMFW=true KERNEL_PROTOCOL=1 BUNDLED_USB=0 ABL_EXTRA=""
  line=$(echo "$SOCS" | awk -F'|' -v c="$1" '$1 == c { print; exit }')
  [ -n "$line" ] || { echo "unknown chipset $1" >&2; usage; }
  IFS='|' read -r _ sign flags <<< "$line"
  [ "$sign" = 0 ] || SIGN=-v$sign
  for flag in $flags; do
    case $flag in
      SOC_ABL_NO_PVMFW) PVMFW=false ;;
      SOC_ABL_NO_KERNEL_PROTOCOL) KERNEL_PROTOCOL=0 ;;
      SOC_ABL_BUNDLED_USB) BUNDLED_USB=1 ;;
      SOC_ABL_TARGET_SM6115) ABL_EXTRA=TARGET_SOC_SM6115=1 ;;
      *) echo "build.sh doesn't know $flag for $1 in Core/Soc.c" >&2; exit 1 ;;
    esac
  done
}

CLEAN=0 ASKED=()
while [ $# -gt 0 ]; do
  case $1 in
    --clean) CLEAN=1 ;;
    -*) echo "unknown option $1" >&2; usage ;;
    all) ASKED+=($CHIPSETS) ;;
    *) ASKED+=("$(echo "$1" | tr A-Z a-z)") ;;
  esac
  shift
done
[ ${#ASKED[@]} -gt 0 ] || usage
for soc in "${ASKED[@]}"; do chipset "$soc"; done

command -v git > /dev/null || { echo "git is needed" >&2; exit 1; }
docker info > /dev/null 2>&1 || { echo "Docker isn't running" >&2; exit 1; }

# The container runs as root, so what it writes into the tree is owned by
# root on a Linux host, which stops git clean and later builds. Hand
# anything not owned by the invoking user back to them, using a container
# because that needs root. Done before fetching too, which mends trees
# from older builds.
reclaim() {
  [ -d build ] && [ -n "$(find build ! -user "$(id -u)" -print -quit 2> /dev/null)" ] || return 0
  docker run --rm --platform linux/amd64 -v "$PWD/build:/build" --entrypoint find "$IMAGE" \
    /build ! -uid "$(id -u)" -exec chown -h "$(id -u):$(id -g)" {} + || true
}
reclaim

Scripts/fetch.sh
mkdir -p build/out

# Build image: the tianocore image plus the packages the build needs. Its
# tag is a hash of its inputs, so it is only rebuilt when they change.
mkdir -p build/image
cp build/edk2/pip-requirements.txt build/image/ 2> /dev/null || : > build/image/pip-requirements.txt
cat > build/image/Dockerfile << EOF
FROM $IMAGE
RUN dnf --assumeyes -q install glibc-devel.i686 python3-setuptools && dnf clean all
RUN pip install -q fonttools==4.67.0
COPY pip-requirements.txt /tmp/
RUN pip install -q -r /tmp/pip-requirements.txt || true
RUN git config --global --add safe.directory '*'
EOF
TAG=openabl-build:$(cat build/image/Dockerfile build/image/pip-requirements.txt | cksum | cut -d' ' -f1)
if ! docker image inspect "$TAG" > /dev/null 2>&1; then
  echo "build: making the build image $TAG (once)"
  docker build -q --platform linux/amd64 -t "$TAG" build/image > /dev/null
fi

# Script for the container: build the program, then the ABL, per chipset.
COMMON=(
  "PREBUILT_HOST_TOOLS=BUILD_CC=clang BUILD_CXX=clang++ LDPATH=-fuse-ld=lld BUILD_AR=llvm-ar"
  QSPA_BOOTCONFIG_ENABLE=0 AB_RETRYCOUNT_DISABLE=0 VERIFIED_BOOT_ENABLED=1
  USER_BUILD_VARIANT=1 DISABLE_PARALLEL_DOWNLOAD_FLASH=0 TARGET_ARCHITECTURE=arm64
  CLANG_PREFIX=aarch64-linux-gnu- BOARD_BOOTLOADER_PRODUCT_NAME=OpenABL
  BOARD_BOOTLOADER_PRODUCT_VERSION="$VERSION" REMOVE_CARVEOUT_REGION=0 ABL_USB_HOST=1
  OPENABL_MENU=1
)
SCRIPT="exec 2>&1
export ABL_CLEAN=$CLEAN
. /openabl/Scripts/abl.sh
"
for soc in "${ASKED[@]}"; do
  chipset "$soc"
  params=("${COMMON[@]}" "PVMFW_ENABLED=$PVMFW" "DISABLE_KERNEL_PROTOCOL=$((1 - KERNEL_PROTOCOL))")
  [ "$BUNDLED_USB" = 1 ] && params+=(ABL_USB_HOST_BUNDLED_STACK=1)
  [ -n "$ABL_EXTRA" ] && params+=("$ABL_EXTRA")
  quoted=$(printf " '%s'" "${params[@]}")
  SCRIPT+="echo \"Building the program for $soc\"
make -s -C /openabl OBJ=build/obj-abl OUT=build/menu/$soc || { echo \"ERROR: the program didn't build for $soc.\"; exit 1; }
build $soc /openabl/build/menu/$soc/openabl-menu.efi $SIGN$quoted || exit 1
"
done

# Progress lines to show; everything else goes only to the log.
show() {
  grep --line-buffered -E "Building the program|Starting build for Chipset|SUCCESS:|ERROR|error:|NOTE:|> Incremental build failed|KiB\)" |
    grep --line-buffered -v "^expr:" | sed 's/^/  /'
}

mtime() { stat -c %Y "$1" 2> /dev/null || stat -f %m "$1"; }

# Stops container $1 once the log has been silent for ten minutes.
watchdog() {
  while sleep 10; do
    if [ $(($(date +%s) - $(mtime "$LOG"))) -gt 600 ]; then
      touch build/.silent
      docker kill "$1" > /dev/null 2>&1 || true
      return
    fi
  done
}

LOG=build/abl-build.log
: > "$LOG"
STARTED=$(date +%s)
echo "build: ${ASKED[*]} in $TAG (log: $LOG)"
# Under emulation the edk2 build tool sometimes hangs with no output. Stop
# the container and retry once; incremental builds pick up where it was.
status=1
for attempt in 1 2; do
  name=openabl-build-$$-$attempt
  rm -f build/.silent
  watchdog "$name" &
  dog=$!
  set +e
  docker run --rm --name "$name" --platform linux/amd64 \
    -v "$PWD:/openabl" -v "$PWD/build/edk2:$WORKSPACE" \
    -v "$PWD/build/qtestsign:/qtestsign:ro" -v "$PWD/build/out:/out" \
    -w "$WORKSPACE" "$TAG" bash -lc "$SCRIPT" 2>&1 | tee -a "$LOG" | show
  status=${PIPESTATUS[0]}
  set -e
  kill "$dog" 2> /dev/null || true
  wait "$dog" 2> /dev/null || true
  [ -f build/.silent ] || break
  echo "build: no output for 10 minutes; the container was stopped"
  status=1
done
rm -f build/.silent
reclaim

echo "build: $((($(date +%s) - STARTED) / 60)) minutes"
for soc in "${ASKED[@]}"; do
  elf=build/out/abl_signed-$(echo "$soc" | tr a-z A-Z).elf
  if [ -f "$elf" ] && [ "$(mtime "$elf")" -ge "$STARTED" ]; then
    echo "  $elf ($(($(wc -c < "$elf") / 1024)) KiB) sha256 $(cut -d' ' -f1 "$elf.sha256")"
  else
    echo "  $soc: not built"
  fi
done
[ "$status" = 0 ] || { echo "build: the build failed; see $LOG" >&2; exit 1; }

for soc in "${ASKED[@]}"; do
  upper=$(echo "$soc" | tr a-z A-Z)
  Scripts/build-recovery-flashable.zip "build/out/abl_signed-$upper.elf" "build/out/openabl-recovery-flashable-$soc.zip"
done

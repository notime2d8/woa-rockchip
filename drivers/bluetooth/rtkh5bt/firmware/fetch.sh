#!/bin/sh
# Download the Bluetooth patches and configs at the commits PROVENANCE.md names
# and check their hashes: RTL8852BS (RG Vita Pro) from Armbian's firmware
# repository, RTL8821CS (Indiedroid Nova) from linux-firmware.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
base=https://raw.githubusercontent.com/armbian/firmware
linux=https://gitlab.com/kernel-firmware/linux-firmware/-/raw/e19d3541fba68f468f3de861fe10ab191c730e88/rtl_bt
get() { # commit or full address, file, sha256
    case $1 in http*) url=$1 ;; *) url=$base/$1/rtl_bt/$2 ;; esac
    curl -fsSL "$url" -o "$here/$2.part"
    echo "$3  $here/$2.part" | sha256sum -c --quiet
    mv "$here/$2.part" "$here/$2"
}
get 46c7dd05853051a0ad6b6703fbbf788791acc8c2 rtl8852bs_fw.bin \
    295488bd7d494e656d4c7941ddd45abde60363f31f90015f411e6cfa409dec74
get 7f2e18ecac75d50acb843395ad07a0f2b9a12a50 rtl8852bs_config.bin \
    efa8915db59c5bc30aaa23e1f264656bbf425fcaf091db0954c27752a1d8f7a0
get $linux/rtl8821cs_fw.bin rtl8821cs_fw.bin \
    3baa2eeaa43c959054687a67771e7435e73b2ff3e79dfb765121d8b7dc719391
# linux-firmware links the RTL8821CS config to this file.
get $linux/rtl8761b_config.bin rtl8821cs_config.bin \
    6ddeb15f23588053e00cb08d25588bd7cf98d60fa93d9478efcef4ae8064a7ac
echo "The firmware files are in $here"

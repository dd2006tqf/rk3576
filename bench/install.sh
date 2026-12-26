#!/bin/bash
# Use only on the target board, from a fresh staging directory containing the package.
set -euo pipefail
umask 077
cd "$(dirname "$0")"
dest=/home/forlinx/IndustrialVision/pixel-1
unit=/etc/systemd/system/iv-pixel.service
if [[ -e "$dest" || -L "$dest" || -e "$unit" || -L "$unit" ]]; then
    echo "Refusing to overwrite existing installation" >&2
    exit 1
fi
sha256sum -c sums
python3 prepare.py
mkdir -m 0750 "$dest"
cp -a bin config models images sums prepare.py station.reference.json desk.png "$dest/"
chown -R root:forlinx "$dest"
chmod -R u=rwX,g=rX,o= "$dest"
install -d -o forlinx -g forlinx -m 0700 "$dest/data"
install -m 0755 mode.sh "$dest/mode.sh"
install -m 0644 iv-pixel.service "$unit"
"$dest/mode.sh" pixel

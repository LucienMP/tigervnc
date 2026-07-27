#!/bin/bash

# Media encoder check
#
# A GPU with RX 6600‑class media encoding requires NVIDIA NVENC (Turing/Ampere/Ada) or Intel Xe‑HPG (Arc) or AMD RDNA2/3 with VCN 3.x/4.x.

for dev in /dev/dri/renderD*; do
    echo -n "$(basename $dev): ";
    lspci -s $(udevadm info -q property -n $dev | grep ID_PATH= | cut -d= -f2 | sed 's/pci-//');
    # /dev/dri/renderD129 
    vainfo --display drm --device $dev | grep -v VLD
    echo "------"
done


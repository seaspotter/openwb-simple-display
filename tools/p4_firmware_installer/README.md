# P4 touch firmware installer

A standalone, one-off tool for the Guition JC8012P4A1C-I-W-Y. Its GSL3680 touch
controller needs a ~18KB firmware image uploaded over I2C at every power-up; the board
library (`lib/chipguy_JC8012P4A1C_display/gsl3680_touch.cpp` in the main project) reads it
from NVS and silently disables touch if it isn't there.

## Why this is a separate tool, not part of the main firmware

The firmware image itself (`lib/p4c6fw/gsl3680_firmware_blob.h`) is Silead's, under the
GNU General Public License v2 (see `LICENSE-GPL-2.0.txt`) — a different, copyleft license
from this project's own MIT. Building it into the always-shipped main firmware image would
make that whole image GPL. Keeping it in its own standalone build avoids that, and matches
how `chipguyhere/ESP32-P4-C6-firmware-installer` (where this tool's logic and the firmware
data both come from) handles the same split itself. See `LICENSE-UPSTREAM.txt` for that
repo's own license breakdown.

On the one unit this was tested against, the blob was **already present in NVS** — likely
factory-loaded during QC — so this tool was never actually needed there. It exists for
whichever boards don't have it.

## Usage

From this directory:

```
pio run -t upload
pio device monitor -b 115200
```

Prints one of: `installed and verified`, `already installed (identical); nothing written`,
or an error. Safe to run repeatedly — it only writes if the blob is missing or different.

`platformio.ini` points at `../../partitions_p4.csv` so the NVS partition lands at the same
offset/size the main firmware uses — the blob is written once and then found by whichever
firmware (this tool's or the real app's) boots next.

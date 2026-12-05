# AQtion network driver for Windows on ARM64

A Windows driver for Marvell AQtion network adapters (PCI vendor `1D6A`) on ARM64 machines. No ARM64 Windows driver for these adapters was found: the Marvell driver entries in the Microsoft Update Catalog are for x64 and x86.

The driver is a port of the Linux `atlantic` driver to an NDIS 6.86 miniport driver.

## State

The driver is **not complete** and was never run on hardware.

Steps 1 to 5 of the plan are written: link, send and receive for Atlantic 1 and Atlantic 2, with checksum offload, large send, jumbo frames, RSS, flow control, wake-on-LAN and PTP hardware timestamps. Step 6 is a record: MACsec is not in the plan, because Windows has no driver interface for it. The driver builds for ARM64 and x64 in the GitHub Actions workflow `build`, and no more than that is proven.

- The plan, with all that is left: [docs/PLAN.md](docs/PLAN.md)
- The first test on hardware: [docs/HARDWARE-TEST.md](docs/HARDWARE-TEST.md)
- The words of this project: [GLOSSARY.md](GLOSSARY.md)
- The two large decisions: [docs/adr](docs/adr/)

## Source

| Folder | Content |
|---|---|
| `src/hw` | The chip code. `tools/port.py` makes it from the Linux driver at a pinned commit; do not change it by hand |
| `src/miniport` | The Windows code, written by hand |
| `tools` | `port.py` and its rules, `port_spec.py`; `layout_check.py` |

The workflow `build` gives an unsigned driver package for each platform as an artifact.

## Target devices

| Generation | Chips | Order |
|---|---|---|
| Atlantic 1 | AQC100, AQC107, AQC108, AQC109, AQC111, AQC112 and their S types | First |
| Atlantic 2 | AQC113 family | Second |

The first test device is `PCI\VEN_1D6A&DEV_00B1`, which the Linux driver names AQC100. A device ID enters the install file only after a test on that real device, so there is no supported device yet.

## Licence

`GPL-2.0-only`, the licence of the Linux `atlantic` driver. See [LICENSE](LICENSE).

Copyright (C) 2014-2019 aQuantia Corporation
Copyright (C) 2019-2020 Marvell International Ltd.

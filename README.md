# AQtion network driver for Windows on ARM64

A Windows driver for Marvell AQtion network adapters (PCI vendor `1D6A`) on ARM64 machines. No ARM64 Windows driver for these adapters was found: the Marvell driver entries in the Microsoft Update Catalog are for x64 and x86.

The driver is a port of the Linux `atlantic` driver to an NDIS 6.86 miniport driver.

## State

The driver is **not complete** and was never run on hardware.

- The plan, with all that is left: [docs/PLAN.md](docs/PLAN.md)
- The words of this project: [GLOSSARY.md](GLOSSARY.md)
- The two large decisions: [docs/adr](docs/adr/)

The three source files at the top of the repository are the first proof of concept. They do not compile, and step 1 of the plan replaces them.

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

---
status: accepted
---

# The Hardware layer is a new port from Upstream at one pinned commit

The **Hardware layer** is written again, function by function, from the Linux `atlantic` driver (`drivers/net/ethernet/aquantia/atlantic` in `torvalds/linux`) at commit `13b364c765e69db1f8446399d8db0b331c23b50c` (2026-10-27). Each function carries the **Upstream** file and line that it comes from. We did not patch the first proof of concept, because it differed from **Upstream** in the firmware version register, the firmware memory read, the reset sequence, and all nine device ID names, and no adapter was available to find more such errors by test.

## Considered options

- **Patch the first proof of concept** and correct only what a hardware test shows to be wrong. Rejected because there was no hardware, so no test could show an error.

## Consequences

- **Upstream** is `GPL-2.0-only`, so the **Port** is `GPL-2.0-only`.
- A reviewer can compare each function with its **Upstream** source without hardware.
- To take a later **Upstream** change, move the pin and port the difference. Do not mix code from two **Upstream** commits.
- The **Hardware layer** keeps the **Upstream** function names, so a search for a name finds both sides.

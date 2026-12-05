---
status: accepted
---

# The Port is an NDIS 6.86 miniport, not a NetAdapterCx driver

The **Miniport layer** uses the NDIS miniport model and declares NDIS 6.86. NetAdapterCx, Microsoft's newer WDF model for network adapters, does most of the work with NDIS for the driver, but we did not find proof that it is in use on ARM64: Microsoft's sample repository (`microsoft/NetAdapter-Cx-Driver-Samples`) is archived since 2023 and its project builds for x64 and Win32 only. Marvell's own x64 driver for these adapters (`aqnic650`, version 3.1.7.0) is an NDIS driver with no WDF lines in its INF, so the NDIS model is proven for this hardware.

## Considered options

- **NetAdapterCx.** Fewer entry points to write. Rejected because its use on ARM64 was not proven, and no hardware was available to find out by test.
- **NDIS 6.30**, the version of the first proof of concept. Rejected because packet timestamps, which **Parity** needs for PTP, start at NDIS 6.82.
- **NDIS 6.89**, the newest version. Rejected because it loads on Windows 11, version 24H2 and later only.

## Consequences

- The driver does not load on Windows 10. Windows 11, version 21H2 has NDIS 6.86; the later releases in Microsoft's NDIS version table have 6.87 and 6.89.
- All miniport entry points and the OID table are written by hand.
- A later move to NetAdapterCx replaces the **Miniport layer** only. The **Hardware layer** does not call NDIS.

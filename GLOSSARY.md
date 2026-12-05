# AQtion driver for Windows on ARM64

The language of the project that brings Marvell AQtion network adapters to Windows on ARM64. It exists because no ARM64 Windows driver for these adapters was found.

## Language

### The work

**Port**:
The Windows on ARM64 driver that this repository builds. Its **Hardware layer** is written again from **Upstream**.
_Avoid_: Rewrite, clone, POC

**Upstream**:
The Linux `atlantic` driver in the mainline Linux kernel, at one pinned commit. It is the only source of truth for chip behavior.
_Avoid_: The latest, the Linux driver, the original

**Hardware layer**:
The part of the **Port** that knows the chip: registers, reset, firmware, rings, link.
_Avoid_: HAL, hw code, chip code

**Miniport layer**:
The part of the **Port** that knows Windows: the NDIS entry points that Windows calls.
_Avoid_: NDIS code, Windows glue

**Complete**:
The state in which the test-signed **Port** moves traffic through a real adapter on an ARM64 machine.
_Avoid_: Done, finished, builds, works

**Build-proven**:
The state in which the whole **Port** compiles cleanly for every target and its install file passes Microsoft's check, with no hardware test yet. It is the last state that is reachable without an adapter.
_Avoid_: Done, complete, ready

**Minimum data path**:
The smallest behavior that moves traffic: one send queue, one receive queue, the standard frame size, and an automatic link.
_Avoid_: MVP, v1, basic driver

**Parity**:
Every **Upstream** feature that Windows can use through its network driver interface. A feature with no Windows interface is out of scope, and the proof is recorded.
_Avoid_: Full feature set, everything, feature complete

**Supported device**:
An adapter whose device ID is in the install file because the **Port** was run on that real device.
_Avoid_: Compatible device, listed ID, known ID

### The chips

**Atlantic 1**:
The first AQtion chip generation: AQC100, AQC107, AQC108, AQC109, AQC111, AQC112 and their S types. **Upstream** drives all of them with one code path.
_Avoid_: AQC107 family, B1

**Atlantic 2**:
The second AQtion chip generation: the AQC113 family. **Upstream** drives it with a second code path.
_Avoid_: Antigua, AQC113

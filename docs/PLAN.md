# Plan: what is left to complete the Port

Words in bold are defined in [GLOSSARY.md](../GLOSSARY.md). The two large decisions are in [docs/adr](adr/).

## Where the repository was on 2026-12-04

| Fact | Source |
|---|---|
| 2 source files and 1 header: `DriverEntry`, `MiniportUnload`, `MiniportInitializeEx` | `DriverEntry.c`, `MiniportInitializeEx.c`, `Aq_utils.h` |
| 18 handlers are declared and registered, and have no body | `Aq_utils.h:484-501`, `DriverEntry.c:21-39` |
| `DriverEntry` sets 6 interrupt members that `NDIS_MINIPORT_DRIVER_CHARACTERISTICS` does not have, and does not set `Header.Type` | `DriverEntry.c:12-14,34-39`; Microsoft DDI page for the structure |
| No project file, no INF, no licence file | file list |
| All 9 device ID names differ from **Upstream** (`0x00B1` is AQC100, not AQC107) | `Aq_utils.h:24-32`; `aq_common.h:27-48` |
| Firmware version read from `0x36C` (**Upstream**: `0x18`) | `MiniportInitializeEx.c:348`; `hw_atl_utils.c:30,962` |
| Firmware memory value read from `0x210` (**Upstream**: `0x20C`), and the wait tests the opposite bit state | `MiniportInitializeEx.c:461,489`; `hw_atl_utils.c:24,306-350` |
| Reset is 1 register write per path (**Upstream**: 12 and 15 writes) | `MiniportInitializeEx.c:413,426`; `hw_atl_utils.c:95-238` |
| Only the firmware 1.x interface is used; **Upstream** has a second interface for firmware 2.x, 3.x and 4.x | `Aq_utils.h:45`; `hw_atl_utils.c:67-93`, `hw_atl_utils_fw2x.c` |

The result: the old files were not kept. Step 1 replaced them.

## Where the repository is now

| Fact | Source |
|---|---|
| Steps 1 and 2 are written: the **Hardware layer** and the **Miniport layer** of the **Minimum data path** on **Atlantic 1** and **Atlantic 2** | `src/hw`, `src/miniport` |
| Step 3 is written: checksum offload, large send, jumbo frames and RSS | `src/miniport/offload.c`, `rss.c`, `send.c`, `receive.c`, `interrupt.c`; `src/atlantic.inx` |
| Step 4 is written: wake-on-LAN, flow control and `OID_GEN_LINK_PARAMETERS` | `src/miniport/power.c`, `link.c`; `src/hw` (10 more functions of **Upstream**); `src/atlantic.inx` |
| Step 5 is written: PTP hardware timestamps for NDIS packet timestamping | `src/miniport/ptp.c`, `send.c`, `receive.c`, `interrupt.c`; `src/hw` (74 more functions of **Upstream**); `src/atlantic.inx` |
| Step 6 is a record: MACsec is not in **Parity**, because Windows has no interface for it | "Step 6: MACsec" below |
| Steps 1 to 5 are **Build-proven**: the driver builds for ARM64 and x64 with zero warnings, and the INF passes InfVerif | Workflow `build`, jobs "Driver ARM64" and "Driver x64" |
| `src/hw` is equal to the text that `tools/port.py` makes from **Upstream** | Workflow `build`, job "Hardware layer equals Upstream" |
| The structures that the firmware reads and writes have the Linux layout: 65 structures with 378 bit-fields, for ARM64 and x64 | The same job, step "Compare the firmware structures with their Linux layout" (`tools/layout_check.py`); the `AQ_STATIC_ASSERT` lines of `src/hw`, which the Microsoft compiler checks |
| The driver was never run. No ARM64 code was run | [HARDWARE-TEST.md](HARDWARE-TEST.md) is the next action |

## Decisions

| Topic | Decision |
|---|---|
| Finish line | **Complete**: the test-signed **Port** moves traffic through a real adapter on an ARM64 machine |
| Interim finish line | **Build-proven**: ARM64 and x64 builds with zero warnings, and the INF passes InfVerif |
| Where builds run | GitHub Actions, hosted `windows-2022` runner (it has the WDK and the ARM64 compiler). Nothing is installed on a developer PC |
| Driver model | NDIS 6.86 miniport ([ADR 0001](adr/0001-ndis-miniport-not-netadaptercx.md)) |
| Recovery | The service work of the driver starts the chip again (`AqRestartCheck` in `src/miniport/adapter.c`). After 3 failed starts in a row it stops to try, and the adapter stays down until the next low power state. After `MiniportShutdownEx` it does not start the chip. The driver has no `MiniportCheckForHangEx` and no `MiniportResetEx`: Microsoft tells a new driver for NDIS 6.83 or later not to have them ("Check-for-Hang and Reset operations in NDIS 6.83 and later") |
| Hardware code | New port from **Upstream** at `13b364c765e6` ([ADR 0002](adr/0002-new-port-from-upstream-at-a-pinned-commit.md)) |
| Feature scope | **Parity**, in the six steps below, one pull request per step |
| Device list | **Supported device** only: an ID enters the INF after a test on that real device |
| Test signing | Secure Boot off and Test Mode on, on the ARM64 test machine only |
| Licence | `GPL-2.0-only`, with an SPDX line in each source file |
| Names | **Upstream** names. `0x00B1` is AQC100 |

## Target layout

```
.github/workflows/build.yml     compares src/hw with Upstream, builds ARM64 + x64, runs InfVerif
tools/port.py                   makes src/hw from Upstream at the pinned commit
tools/port_spec.py              the parts of Upstream that the Port takes, and each change with its reason
tools/layout_check.py           proves with clang that the firmware structures have the Linux layout
src/atlantic.vcxproj            WDK project, NDIS 6.86 miniport
src/atlantic.inx                install file
src/miniport/                   Miniport layer (knows Windows), written by hand
    miniport.h                  the adapter structure and the constants
    driver.c                    DriverEntry, unload
    adapter.c                   initialize, halt, pause, restart, shutdown, PnP event, start the chip again
    oid.c                       OID requests
    send.c                      send path, send cancel, send completion, checksum and large send
    receive.c                   receive queues, receive indication, return of buffers
    interrupt.c                 interrupt and deferred work, one vector for each receive queue
    link.c                      link state to Windows, service timer
    offload.c                   settings of the registry, offload capabilities and offload OIDs
    rss.c                       RSS capabilities and the RSS OID
    power.c                     power states, wake-on-LAN capabilities and OIDs
    ptp.c                       PTP: the clock of the chip, send and receive timestamps
src/hw/                         Hardware layer (knows the chip, calls no NDIS function)
    aq_compat.h                 written by hand: the Linux names that the Upstream text uses
    aq_hw.h                     the one interface between the two layers
    aq_hw_utils.c               register read and write
    aq_pci_func.c               the table of device IDs and their chip operations
    hw_atl_llh.c/.h             register fields
    hw_atl_utils.c/.h           reset, firmware 1.x, MAC address, statistics
    hw_atl_utils_fw2x.c         firmware 2.x, 3.x, 4.x
    hw_atl_b0.c/.h              Atlantic 1 data path
    hw_atl2_llh.c/.h            Atlantic 2 register fields
    hw_atl2_utils.c/.h          Atlantic 2 reset, and the structures of its firmware interface
    hw_atl2_utils_fw.c          Atlantic 2 firmware: link, MAC address, statistics
    hw_atl2.c/.h                Atlantic 2 data path; it uses the ring functions of hw_atl_b0.c
docs/HARDWARE-TEST.md           the procedure for the first test day
```

Each file of `src/hw` but `aq_compat.h` is made by `tools/port.py`. Do not change these files by hand: change `tools/port_spec.py`, then run `python tools/port.py fetch` and `python tools/port.py gen`. `python tools/port.py check` compares the files with the made text, byte for byte.

## Step 1: Minimum data path on Atlantic 1

**Miniport layer**, all new:

| Entry point | Work |
|---|---|
| `DriverEntry`, unload | Register as NDIS 6.86 with `Header.Type`, revision 3; no interrupt members |
| Initialize, halt | Map the first memory range, start the **Hardware layer**, allocate rings and buffers, register the interrupt and the attributes; undo all of it in halt |
| Pause, restart | A software gate: the chip continues to run. Pause gives the send queue back, drops received frames, and waits for the frames that Windows holds |
| OID request, cancel | Packet filter, multicast list, MAC addresses, link state, statistics from the firmware counters, interrupt moderation, power (a full stop of the chip for a low power state, a full start for D0) |
| Send, cancel send | Copy each frame into a driver buffer, one TX descriptor per frame; complete on the TX head update |
| Receive, return | Indicate frames from the driver's own buffers, refill when Windows returns them. A frame in more than one descriptor is dropped |
| Interrupt | One vector: line, MSI or MSI-X. Deferred work for RX and TX; a timer reads the link one time in each second |
| PnP event | Surprise removal: mark the adapter as removed (Thunderbolt unplug) |
| Send watch, shutdown | The service work starts the chip again when the TX ring does not move for 3 periods of the service timer. **Upstream** has no such step: `aq_ndev_ops` (`aq_main.c:459`) has no `ndo_tx_timeout`. The interrupts go off at shutdown |

**Hardware layer**, each function from **Upstream** at the pinned commit:

| Area | **Upstream** functions |
|---|---|
| Firmware start | `hw_atl_utils_initfw` (`hw_atl_utils.c:67`), `hw_atl_utils_soft_reset` (`:240`), `_soft_reset_flb` (`:95`), `_soft_reset_rbl` (`:171`), `hw_atl_utils_hw_chip_features_init` (`:830`) |
| Firmware 1.x | `hw_atl_utils_mpi_create` (`:599`), `hw_atl_utils_init_ucp` (`:473`), `_fw_downld_dwords` (`:306`), `_fw_upload_dwords` (`:416`), `_mpi_set_speed` (`:649`), `_mpi_set_state` (`:660`), `_mpi_get_link_status` (`:699`), `_get_mac_permanent` (`:742`), `_update_stats` (`:867`), `hw_atl_fw1x_deinit` (`:859`) |
| Firmware 2.x to 4.x | `aq_fw2x_init` (`hw_atl_utils_fw2x.c:95`), `_deinit` (`:115`), `_set_link_speed` (`:179`), `_set_state` (`:221`), `_update_link_status` (`:247`), `_get_mac_permanent` (`:279`), `_update_stats` (`:301`), `_renegotiate` (`:514`) |
| Chip start and stop | `hw_atl_b0_hw_reset` (`hw_atl_b0.c:115`), `_hw_qos_set` (`:152`), `_hw_init_tx_path` (`:449`), `_hw_init_rx_path` (`:487`), `_hw_mac_addr_set` (`:536`), `_hw_init` (`:561`), `_hw_start` (`:645`), `_hw_stop` (`:1208`) |
| Rings | `_hw_ring_tx_init` (`:800`), `_hw_ring_rx_init` (`:758`), `_hw_ring_tx_start` (`:631`), `_hw_ring_rx_start` (`:638`), `_hw_ring_tx_stop` (`:1215`), `_hw_ring_rx_stop` (`:1222`), `_hw_ring_tx_xmit` (`:661`), `_hw_ring_tx_head_update` (`:889`), `_hw_ring_rx_fill` (`:829`), `_hw_ring_rx_receive` (`:915`) |
| Interrupts | `_hw_irq_enable` (`:1015`), `_hw_irq_disable` (`:1022`), `_hw_irq_read` (`:1032`), `_hw_interrupt_moderation_set` (`:1119`) |
| Filters | `_hw_packet_filter_set` (`:1041`), `_hw_multicast_list_set` (`:1079`) |
| Register access | The functions of `hw_atl_llh.c` that the functions above call |

**Build**: `build.yml`, `atlantic.vcxproj`, `atlantic.inx`. The INF has no device ID that is not a **Supported device**; until the first hardware test it carries `DEV_00B1` only, marked as not tested.

Three compiler warnings are off in the **Hardware layer** only, because the **Upstream** text causes them: C4100, C4201, C4214 (`src/hw/aq_compat.h`). The **Miniport layer** builds with all warnings of level 4.

Two tools of the WDK build are off in the workflow, because they fail on the hosted runner (`build.yml` has the error texts): the InfVerif build task (the workflow runs `infverif.exe` itself), and ApiValidator for ARM64 (the x64 job runs it on the same source files).

Exit: **Build-proven**.

### Not in step 1

| Item | State | When |
|---|---|---|
| `aq_phy.c` | Not in the **Port**. For a chip with a twisted-pair port, **Upstream** calls `aq_phy_init` (`aq_nic.c:446`). For AQC111 and AQC112, which have the quirk `AQ_NIC_QUIRK_BAD_PTP` (`src/hw/hw_atl_b0.c`), it then calls `aq_phy_disable_ptp` (`aq_nic.c:455`); its comment says that PTP is "known to cause datapath problems" on those chips. The **Port** offers no PTP on a chip with this quirk (step 5) | Before the first test of such a chip. AQC100 has the media type fibre |
| `hw_atl_a0.c` (revision A0 chips) | Not in the **Port**. `tools/port_spec.py` removes their entries from the device table | No step |
| `OID_GEN_LINK_PARAMETERS` | Not in the OID list, although Microsoft's list of mandatory OIDs has it. The driver offers all link speeds of the chip | Step 4 |
| Flow control | Off (`AqCfgStart` in `src/miniport/adapter.c`) | Step 4 |
| Frames longer than 1518 bytes | Dropped in the send path and in the receive path | Step 3 |
| Wake | The power management capabilities that the driver reports are all zero | Step 4 |

## Step 2: Minimum data path on Atlantic 2

| Area | **Upstream** functions |
|---|---|
| Firmware | `hw_atl2_utils_initfw` (`hw_atl2_utils.c:33`), `_soft_reset` (`:70`), and the `aq_a2_fw_*` functions of `hw_atl2_utils_fw.c` (718 lines): init, deinit, link speed, state, link status, MAC address, statistics |
| Chip | `hw_atl2_hw_reset` (`hw_atl2.c:137`), `_hw_qos_set` (`:240`), `_hw_init_tx_path` (`:440`), `_hw_init_new_rx_filters` (`:476`), `_hw_init_rx_path` (`:595`), `_hw_mac_addr_set` (`:647`), `_hw_init` (`:676`), ring init (`:733`, `:745`), `_hw_packet_filter_set` (`:759`), `_hw_multicast_list_set` (`:769`), `_hw_interrupt_moderation_set` (`:812`), `_hw_stop` (`:904`) |
| Selection | The **Miniport layer** selects the Atlantic 1 or Atlantic 2 operations by device ID, as `aq_pci_func.c:59-92` does |

**Miniport layer**: the memory for the private data of the Atlantic 2 **Hardware layer** (`aq_hw_caps_s.priv_data_len`), and the total byte counters as **Upstream** makes them (`aq_nic.c:1092`). All other entry points are those of step 1.

Three calls of **Upstream** that step 1 did not have are in this step, for both generations. A review of step 2 found them:

| Call | **Upstream** | Why |
|---|---|---|
| `hw_tc_rate_limit_set` at each link-up | `aq_nic.c:214`; `hw_atl_b0.c:332`, `hw_atl2.c:325` | No other function writes the weight and the credit of the traffic class in the send scheduler of the chip |
| `set_downshift` with 0 after the chip reset | `aq_nic.c:434`; `hw_atl_utils_fw2x.c:612`, `hw_atl2_utils_fw.c:687` | **Upstream** sets its default (no downshift) at each start |
| `set_media_detect` with "off" after the chip reset | `aq_nic.c:435`; `hw_atl_utils_fw2x.c:633` | The same, for media detect |

Exit: **Build-proven** with both generations.

### Not in step 2

| Item | State | When |
|---|---|---|
| PTP on Atlantic 2 | In step 2, `tools/port_spec.py` removed the PTP clock start from `hw_atl2_hw_reset` and the PTP ring branch from the two ring init functions | Step 5 took these rules away |
| Receive filters of Atlantic 2 for one protocol, address or VLAN (`hw_atl2_hw_fl2_set`, `_fl3l4_set`, `_vlan_set`, `hw_atl2.c:1381-1596`) | Step 5 added `hw_atl2_hw_fl3l4_set`, `hw_atl2_hw_fl2_set` and `hw_atl2_hw_fl2_clear`, and the same functions of Atlantic 1; PTP uses the first one. The VLAN filter functions are not in the **Port**. No function of the **Miniport layer** sets a filter for a user | No step yet. See the missing checks |
| An Atlantic 2 device ID in the install file | Not there: no Atlantic 2 adapter was tested. [HARDWARE-TEST.md](HARDWARE-TEST.md), "A different device ID", tells how to add one for a test | After the first test |
| Byte counters for each frame type on Atlantic 2 | Not reported: the B0 firmware interface gives only the total (`aq_a2_fill_b0_stats` in `src/hw/hw_atl2_utils_fw.c`) | No step |

## Step 3: Offloads, jumbo frames, RSS

The **Hardware layer** had all functions of this step after steps 1 and 2. Step 3 changes only the **Miniport layer** and the install file.

| Feature | **Upstream** | **Miniport layer** |
|---|---|---|
| Checksum offload, send | `aq_nic_map_skb` (`aq_nic.c:703`) sets `is_ip_cso`, `is_tcp_cso` and `is_udp_cso` on the first data descriptor | `AqTxGetInfo` and `AqTxFrame` (`src/miniport/send.c`) set the same members from the checksum data that Windows gives with the frame |
| Checksum offload, receive | `hw_atl_b0_hw_offload_set` (`hw_atl_b0.c:273`), `aq_rx_checksum` (`aq_ring.c:392`) | `AqRxChecksumInfo` (`receive.c`) reports only a good checksum, only for a frame in one buffer, and only after Windows set the encapsulation |
| Large send | Context descriptor in `aq_nic_map_skb` and `hw_atl_b0_hw_ring_tx_xmit` (`hw_atl_b0.c:661`) | Large send version 2 for IPv4 and IPv6. `AqTxLsoHeaders` (`send.c`) makes the headers equal to those of Linux: see the table below |
| Jumbo frames | Receive buffers of 2048 bytes; a longer frame comes in more descriptors (`__aq_ring_rx_clean`, `aq_ring.c:581`) | `*JumboPacket` from 1514 to 9014 bytes. `AqRxAdd` (`receive.c`) joins the buffers of a frame; `AqTxCopy` (`send.c`) uses one descriptor for each 2048 bytes |
| RSS | `aq_nic_cfg_update_num_vecs` (`aq_nic.c:66`), `aq_nic_rss_init` (`aq_nic.c:45`), `hw_atl_b0_hw_rss_hash_set` (`hw_atl_b0.c:209`), `_hw_rss_set` (`:237`) | Up to 8 receive queues, each with its ring and its interrupt vector (`AqQueueCount` in `adapter.c`). `AqOidRssParameters` (`rss.c`) gives the table and the key of Windows to the chip, and `AqMessageIsr` (`interrupt.c`) runs the DPC of a queue on the processor that Windows gave |
| Settings | `ethtool` of Linux | 10 standardized keywords in `src/atlantic.inx`, which `AqReadSettings` (`offload.c`) reads; `OID_TCP_OFFLOAD_PARAMETERS`, `OID_OFFLOAD_ENCAPSULATION`, `OID_GEN_RECEIVE_SCALE_PARAMETERS` |

### The headers of a large send frame

**Upstream** changes no header field of a large frame, so the chip was proven only with the headers that Linux makes. Windows makes different headers. The driver changes its copy of the frame:

| Field | Windows, large send version 2 | Linux | Source |
|---|---|---|---|
| IPv4 total length | 0 | The length | Microsoft, "Offloading the segmentation of large TCP packets"; Linux `net/ipv4/ip_output.c:108` |
| IPv4 header checksum | Not set | Valid | The same Microsoft page; Linux `net/ipv4/ip_output.c:109` |
| IPv6 payload length | 0 | The length | The same Microsoft page; Linux `net/ipv6/ip6_output.c:354` |
| TCP checksum | The sum of the addresses and the protocol | The same sum, with the TCP length | The same Microsoft page; Linux `include/net/tcp.h:2488`, `include/net/ip6_checksum.h:60` |

The Linux lines are those of the tree at the pinned commit.

### Differences from Upstream in step 3

| Item | **Port** | **Upstream** |
|---|---|---|
| Send rings | One, on vector 0 | One for each vector (`aq_vec.c`) |
| Interrupt messages | One for each receive queue. The link state is read one time in each second. From step 5 on: one more for PTP when `*PtpHardwareTimestamp` is 1 | Also one for the link state and one for PTP (`aq_nic.c:69`) |
| RSS before Windows sets it, and after Windows switches it off | All frames go to ring 0 | The frames are spread on all rings (`aq_nic.c:45`) |
| Hash value of a received frame | Not given to Windows | Given to Linux (`aq_ring.c`, `skb_set_hash`) |
| Frame types with a hash on **Atlantic 2** | The types that the last request of Windows named (`AqRssHashTypes` in `rss.c`), from the four that the driver reports: IPv4, TCP on IPv4, IPv6, TCP on IPv6 | All types of the register, UDP also (`hw_atl2.c:595`, `HW_ATL2_RPF_RSS_HASH_TYPE_ALL`) |
| A failed start | The driver stops the rings and the chip (`AqChipStop` in `adapter.c`), as `aq_ndev_open` does with `aq_nic_stop` (`aq_main.c:73`) | The same |
| Largest TCP payload of a large frame | 32768 bytes: at most 17 data descriptors of 2048 bytes | The frame of Linux: at most 18 data parts (the linear part and `MAX_SKB_FRAGS` = 17 fragments, Linux `net/Kconfig:292`) |
| Checksum for an IPv4 frame with IP options or an IPv6 frame with extension headers | The driver tells Windows that it cannot do it | No test of the headers |
| Large send for an IPv6 frame with extension headers | The driver tells Windows that it cannot do it, and drops such a frame | "Bad GSO mode" and no send when the header after the IPv6 header is not TCP or UDP (`aq_nic.c:737`) |

### Not in step 3

| Item | State | When |
|---|---|---|
| VLAN tag insert and strip (`is_vlan_tx_insert`, `is_vlan_rx_strip`) | Off (`AqCfgStart`). The **Hardware layer** has the code | No step |
| LRO (Windows: receive segment coalescing) | Off (`cfg->is_lro`). The **Hardware layer** has the code | No step |
| Large send version 1, UDP segmentation | Not offered. **Upstream** has `NETIF_F_GSO_UDP_L4` for UDP | No step |
| More than one send ring | See the differences | No step |

## Step 4: Wake-on-LAN and flow control

The **Hardware layer** gets 10 more functions of **Upstream** by rule (`tools/port_spec.py`), and the firmware tables get their `set_power`, `set_flow_control` and `get_flow_control` entries of **Upstream** again. The **Miniport layer** gets `power.c`.

| Feature | **Upstream** | Windows side |
|---|---|---|
| Wake on a magic packet (`WAKE_MAGIC`) | `aq_fw1x_set_wake_magic` (`hw_atl_utils.c:967`), `aq_fw1x_set_power` (`:1010`), `aq_fw2x_set_wol` (`hw_atl_utils_fw2x.c:358`), `aq_fw2x_set_power` (`:403`), `aq_a2_fw_set_wol_params` (`hw_atl2_utils_fw.c:469`), `aq_a2_fw_set_power` (`:495`) | The capability in `NDIS_PM_CAPABILITIES` (`AqPowerCapabilities` in `power.c`); keyword `*WakeOnMagicPacket` |
| Wake when the link comes up (`WAKE_PHY`) | The same functions. `aq_fw1x_set_power` reads only `WAKE_MAGIC` | Wake on media connect, which Windows uses for "D3 on disconnect" (Microsoft, "Low Power on Media Disconnect"). Not offered with the firmware 1.x interface. Keyword `*DeviceSleepOnDisconnect` |
| Flow control | `aq_nic_update_link_status` (`aq_nic.c:164`), `hw_atl_b0_set_fc` (`hw_atl_b0.c:130`), `aq_fw2x_set_flow_control` (`hw_atl_utils_fw2x.c:525`), `aq_fw2x_get_flow_control` (`:537`), `aq_a2_fw_set_flow_control` (`hw_atl2_utils_fw.c:555`), `aq_a2_fw_get_flow_control` (`:568`) | Keyword `*FlowControl`; the pause functions in the link state (`link.c`) |
| Speed, duplex and pause frames while the adapter runs | `aq_nic_set_link_ksettings` (`aq_nic.c:1312`), `aq_ethtool_set_pauseparam` (`aq_ethtool.c:792`) | `OID_GEN_LINK_PARAMETERS` (`AqOidLinkParameters` in `link.c`) |

### The power states

| Event | **Upstream** | **Port** |
|---|---|---|
| The wake modes | One setting, `cfg->wol`, which `ethtool` changes (`aq_ethtool.c:633`). The default is `WAKE_MAGIC` (`AQ_CFG_WOL_MODES`) | Windows gives them with `OID_PM_PARAMETERS` before each low power state (Microsoft, "Low Power for Wake on LAN"). NDIS reads the keywords of the INF, not the driver (`AqOidPmParameters`) |
| To a low power state | `aq_suspend_common` (`aq_pci_func.c:379`): `aq_nic_stop`, `aq_nic_deinit` with `link_down` = no wake mode, `aq_nic_set_power` (`aq_nic.c:1454`) | `AqSetPower`: `AqNicDown` with `LinkDown` = no wake mode, then `set_power` of the firmware table |
| To D0 | `atl_resume_common` (`aq_pci_func.c:400`): `aq_nic_init`, `aq_nic_start` | `AqSetPower`: `AqNicUp`, which starts with a reset of the chip |
| The wake signal of the bus | `device_set_wakeup_enable` (`aq_ethtool.c:648`) | NDIS sends `IRP_MN_WAIT_WAKE` to the bus driver (the same Microsoft page, step 4) |

### Differences from Upstream in step 4

| Item | **Upstream** | **Port** |
|---|---|---|
| Wake after a shutdown of the computer | `aq_nic_shutdown` (`aq_nic.c:1530`) gives the wake modes to the firmware, and `aq_pci_shutdown` (`aq_pci_func.c:364`) arms the bus | `AqShutdownEx` stops the chip only. No page of Microsoft that was read says that NDIS gives wake settings before a shutdown |
| `*DeviceSleepOnDisconnect` | No such function: `WAKE_PHY` is a wake mode for the sleep of the computer | The default in the INF is 0. Microsoft's default is 1. With 1, Windows puts the adapter in D3 when the cable is removed, and only the wake signal brings it back |
| `*FlowControl` | `fc.req` has the directions that the driver asks for, and the firmware negotiates the result | The values 0 to 3. The value 4 of Microsoft, "Auto Negotiation", is not in the INF |
| The pause functions that the link state reports | `fc.cur`, which each read of the link state changes | The value that the chip got at the last change of the speed (`hw_set_fc` is called only then, as **Upstream**) |
| The auto-negotiation flags of `OID_GEN_LINK_PARAMETERS` | One switch for speed and duplex | A request must set all three flags for speed and duplex, or none. A different request gets `NDIS_STATUS_NOT_SUPPORTED` |
| Flow control with the firmware 1.x interface | No `set_flow_control` and no `get_flow_control`: the result is always "off" after the link comes up | The same. The driver reports "pause frames not supported" |
| The flag for auto-negotiation of the pause frames | `aq_ethtool_set_pauseparam` refuses a request with `autoneg` on (`aq_ethtool.c:801`) | `OID_GEN_LINK_PARAMETERS` reads the flag `NDIS_LINK_STATE_PAUSE_FUNCTIONS_AUTO_NEGOTIATED` as "the directions of the `*FlowControl` keyword" |
| `OID_GEN_LINK_PARAMETERS` with the firmware 1.x interface | Speed and pause frames are two requests of Linux, and the pause request is refused (`aq_ethtool.c:798`) | One request has the two parts. A request for no pause frames, or for their auto-negotiation, changes only the speed. A request for pause frames gets `NDIS_STATUS_NOT_SUPPORTED` |
| The link state after `OID_GEN_LINK_PARAMETERS` | No such step | The service work sends the link state in its next period when a setting changed (Microsoft's page of the OID asks for it). Only the service work sends a link state, so two of them cannot come to Windows in the wrong order |
| The service timer in a low power state | `aq_nic_stop` stops the timer and waits for the service work (`aq_nic.c:1434`) | The driver cancels the timer (Microsoft, `OID_PNP_SET_POWER`: "Cancel all NDIS timers") and starts it again at D0. It does not wait for a service work that is in the queue: that work finds the chip stopped and does not touch it |
| A failed start at the return to D0 | `atl_resume_common` gives the error to Linux, and it calls `aq_nic_deinit` with `link_down` (`aq_pci_func.c:428`) | Microsoft's page of `OID_PNP_SET_POWER` has no status for a failure. The driver tells the firmware to drop the link in the same way, completes the request with success, and the service work starts the chip again, at most 2 more times (`AqStartResult` and `AqRestartCheck` in `adapter.c`) |
| The wake modes after a failed start | `aq_suspend_common` calls `aq_nic_deinit` and `aq_nic_set_power` in each case (`aq_pci_func.c:392`) | Only when the chip was up (`AqSetPower` in `power.c`, `AqNicDown` in `adapter.c`): a chip that did not start gets no wake modes |

### Not in step 4

| Item | State | When |
|---|---|---|
| Energy-efficient Ethernet (`set_eee_rate`, `get_eee_rate`; Windows has the keyword `*EEE`) | The rules remove these operations from the firmware tables | No step |
| Wake in the S0 low power idle state (`*ModernStandbyWoLMagicPacket`) | Not in the INF. Microsoft's default is 0 | No step |
| Wake patterns, ARP offload and NS offload in a low power state | **Upstream** has none: `AQ_NIC_WOL_MODES` is `WAKE_MAGIC` and `WAKE_PHY` | Not in **Parity** |
| The reason of a wake (`NDIS_STATUS_PM_WAKE_REASON`) | The driver does not report the capability. **Upstream** reads no wake reason | Not in **Parity** |

## Step 5: PTP

The **Hardware layer** gets 74 more functions of **Upstream** by rule (`tools/port_spec.py`), and the chip tables get their PTP and filter entries of **Upstream** again. The **Miniport layer** gets `ptp.c`. The Windows side is NDIS packet timestamping (NDIS 6.82 and later): it gives Windows the hardware timestamps of PTP version 2 frames in UDP, and the value of the clock of the adapter.

| Feature | **Upstream** | Windows side |
|---|---|---|
| The clock of the chip | Start: `aq_ptp_init` (`aq_ptp.c:1399`). **Atlantic 1**: `aq_fw3x_enable_ptp` (`hw_atl_utils_fw2x.c:447`), `hw_atl_b0_get_ptp_ts` (`hw_atl_b0.c:1232`). **Atlantic 2**: `hw_atl2_enable_ptp` (`hw_atl2.c:916`), `aq_get_ptp_ts` (`:933`) | `OID_TIMESTAMP_GET_CROSSTIMESTAMP` (`AqOidCrossTimestamp` in `ptp.c`): the counter of Windows, the clock, and the counter again |
| The PTP rings and their interrupt vector | `aq_ptp_ring_alloc` (`aq_ptp.c:1172`), `aq_ptp_ring_init` (`:1056`), `aq_ptp_ring_start` (`:1115`), `aq_ptp_ring_stop` (`:1144`), `aq_ptp_poll` (`:867`). The vector is the last one (`aq_nic.c:472`) | `AqPtpAllocate`, `AqPtpInit`, `AqPtpStart`, `AqPtpStop` in `ptp.c`; `AqDpcPtp` in `interrupt.c` |
| Receive timestamp | A filter puts the frames for the UDP port 319 into the PTP receive ring: `aq_ptp_dpath_enable` (`aq_ptp.c:634`), `hw_atl_b0_hw_fl3l4_set` (`hw_atl_b0.c:1466`), `hw_atl2_hw_fl3l4_set` (`hw_atl2.c:1381`). The chip puts the timestamp after the frame: `hw_atl_b0_rx_extract_ts` (`hw_atl_b0.c:1386`), `hw_atl2_hw_rx_extract_ts` (`hw_atl2.c:963`) | `NdisSetNblTimestampInfo` on the received list (`AqRxAdd` and `AqRxPrepare` in `receive.c`) |
| Send timestamp | `aq_ndev_start_xmit` (`aq_main.c:97`) and `aq_ptp_xmit` (`aq_ptp.c:959`) put each PTP frame into the PTP send ring. **Atlantic 1** gives the timestamps in a third ring: `hw_atl_b0_hw_ring_hwts_rx_fill` (`hw_atl_b0.c:849`), `hw_atl_b0_hw_ring_hwts_rx_receive` (`:871`), `hw_atl_b0_extract_hwts` (`:1419`). **Atlantic 2** writes the timestamp into the descriptor: `hw_atl2_hw_ring_tx_ptp_get_ts` (`hw_atl2.c:946`) | A list with a PTP frame as its first frame goes back to Windows with the timestamp of that frame (`AqTxDrain` in `send.c`; `AqPtpTxSend`, `AqPtpTxReclaim` in `ptp.c`) |
| The delay of the PHY at each speed | `aq_ptp_tm_offset_set` (`aq_ptp.c:112`). The firmware gives the values of **Atlantic 1**; `hw_atl2.h` has the values of **Atlantic 2** | As **Upstream**: subtracted from a receive timestamp and added to a send timestamp (`AqPtpLinkChange`) |
| The switch | Linux switches the timestamps on and off while the adapter runs: `aq_ptp_hwtstamp_config_set` (`aq_ptp.c:815`) | Keyword `*PtpHardwareTimestamp`, default 0 (Microsoft, "Standardized INF keywords for NDIS packet timestamping"). The driver reads it at the start |

### What the driver tells Windows

`AqPtpIndicate` sends `NDIS_STATUS_TIMESTAMP_CAPABILITY` and `NDIS_STATUS_TIMESTAMP_CURRENT_CONFIG` at the end of `AqInitializeEx`, if the adapter can make timestamps. With the keyword 0, all values of the current configuration are "off".

| Value | Content | Proof |
|---|---|---|
| `HardwareClockFrequencyHz` | 1,000,000,000 | The clocks count nanoseconds: `hw_atl_b0_get_ptp_ts` makes the value from seconds and nanoseconds, and `hw_atl2_adj_clock_freq` sets the step of the **Atlantic 2** clock in nanoseconds |
| `CrossTimestamp` | TRUE | The driver has `OID_TIMESTAMP_GET_CROSSTIMESTAMP` |
| `PtpV2OverUdpIPv4EventMsgReceiveHw`, `PtpV2OverUdpIPv4EventMsgTransmitHw` | TRUE | The filters are for the UDP port 319, the port of the event messages. **Upstream** reports the same to Linux: the event filters only (`aq_ethtool.c:673`) |
| `PtpV2OverUdpIPv6EventMsgReceiveHw`, `PtpV2OverUdpIPv6EventMsgTransmitHw` | TRUE on **Atlantic 2** only | **Atlantic 1** gets one filter, for IPv4 (`aq_ptp.c:663`) |
| All other flags | FALSE | No source proves a timestamp for other frames |

### Differences from Upstream in step 5

| Item | **Upstream** | **Port** |
|---|---|---|
| Interrupt message for PTP | One vector is kept for PTP in each case (`aq_nic_cfg_update_num_vecs`, `aq_nic.c:69`) | Kept only with the keyword 1 (`AqQueueCount` in `adapter.c`). The adapter then can have fewer receive queues, also when the firmware reports no PTP: the number of queues is a power of 2, so 8 interrupt messages give 4 queues, not 8 |
| Frames that get a timestamp on receive | The filter that Linux selects: UDP, the frame type `0x88F7`, or the two (`aq_ptp_parse_rx_filters`, `aq_ptp.c:784`) | The UDP filters only. Microsoft: "PTP over raw Ethernet is not supported" (the keyword page). A send frame with the type `0x88F7` goes to the PTP send ring, as **Upstream**, so that the send timestamps of **Atlantic 1** stay in step |
| **Atlantic 2**: destination addresses of the receive filters | 224.0.1.129, 224.0.0.107, ff0e::181 and ff02::6b (`aq_ptp.c:31-37`) | The same. Microsoft's page "Attaching timestamps to packets" says that a driver should not limit the timestamps to the multicast addresses; each filter of **Upstream** for **Atlantic 2** has an address |
| A chip with the quirk `AQ_NIC_QUIRK_BAD_PTP` (AQC111, AQC112) | PTP is switched off in the PHY (`aq_nic.c:455`) | No PTP (`AqPtpWanted`). `aq_phy.c` is not in the **Port**, so the PHY is not changed |
| The value of the clock | Set to the time of Linux, and changed by Linux (`aq_ptp_clock_init`, `aq_ptp.c:1370`; `aq_ptp_adjfine`, `:306`) | Never set and never changed: Windows wants "the raw hardware clock value" (Microsoft, `OID_TIMESTAMP_GET_CROSSTIMESTAMP`). The clock of **Atlantic 2** starts again at each start of the chip (`hw_atl2_tsg_clock_reset` in `hw_atl2_enable_ptp`) |
| A send timestamp that does not come | **Atlantic 1**: 10 seconds after the last PTP send, all frames that wait are dropped (`AQ_PTP_TX_TIMEOUT`, `aq_ptp.c:25`, `:262`). **Atlantic 2**: 1 second after the newest PTP send of the ring (`ptp_ts_deadline`, `aq_nic.c:839`, `aq_ring.c:319`) | `AQ_PTP_WAIT_PERIODS` periods of the service timer, which is 1 to 2 seconds. **Atlantic 2**: for each frame. **Atlantic 1**: when the oldest frame that waits has that age, all frames that wait go back. The list goes back to Windows with the timestamp 0, which is "no timestamp" |
| A list of Windows with more than one frame | Not possible: Linux gives one frame at a time | Each PTP frame of the list goes to the PTP send ring. The list gets the send timestamp of its first frame, as Microsoft tells ("Attaching timestamps to packets"), and it goes back to Windows when all its frames are in a ring and the wait for that timestamp is over |
| A send list with no PTP frame as its first frame | No such step | With PTP on, each send list gets the timestamp 0 before its frames go to a ring: Microsoft tells the driver to give zero when no timestamp is made |
| No space in the PTP send ring | The frame is dropped (`aq_ptp.c:978`) | The same, with the status `NDIS_STATUS_RESOURCES` |
| No space in the list of the frames that wait for a timestamp | The frame goes back to Linux for a later send (`NETDEV_TX_BUSY`, `aq_ptp.c:987`). The list has as many places as the receive ring has descriptors (`aq_ptp.c:1203`) | The frame is dropped, with the status `NDIS_STATUS_RESOURCES`. The list has 64 places (`AQ_PTP_WAIT_COUNT`) |
| A send timestamp of **Atlantic 2** that is not there when the chip is done with the frame | `aq_ring_tx_clean` stops at the frame (`aq_ring.c:318`), and `aq_ptp_poll` runs again until the timestamp is there (`aq_ptp.c:881`, `:931`) | No poll. The list waits for the next interrupt of the PTP vector or for the service work, which comes one time in each second |
| A frame of the PTP receive ring in more than one buffer | The timestamp is read from the first buffer (`aq_ring.c:679`) | The frame is dropped and counted as a receive error |
| A later fragment of an IPv4 datagram | No test for a fragment (`aq_main.c:110`) | Not a PTP frame: it has no UDP header |
| `cfg->is_ptp` | True with fewer than 3 traffic classes (`aq_nic.c:1670`) | The same from step 5 on, also with the keyword 0. In steps 1 to 4 it was false. With the value true, `hw_atl_b0_hw_qos_set` and the same function of **Atlantic 2** keep a part of the frame memory of the chip for the PTP traffic class, and they do not write the arbiter mode of the send scheduler ("MAC FW sets arb mode itself if PTP is enabled") |

### Not in step 5

| Item | State | When |
|---|---|---|
| Clock set and clock speed (`aq_ptp_adjfine`, `aq_ptp_adjtime`, `aq_ptp_settime`, `aq_ptp.c:306-368`, with the chip operations `hw_adj_sys_clock`, `hw_set_sys_clock` and `hw_adj_clock_freq`) | Not in **Parity**. The WDK headers have three timestamp requests, and all three are queries (`OID_TIMESTAMP_CAPABILITY`, `OID_TIMESTAMP_CURRENT_CONFIG`, `OID_TIMESTAMP_GET_CROSSTIMESTAMP`, `ntddndis.h:10865-10884`). Microsoft's overview page: Windows uses the clock of the adapter "as a free running clock" | No step |
| The pins of the chip: pulse output, external timestamps, `sync1588` (`aq_ptp_gpio_feature_enable`, `aq_ptp.c:519`, with the chip operations `hw_gpio_pulse`, `hw_extts_gpio_enable`, `hw_get_sync_ts` and `hw_ts_to_sys_clock`) | Not in **Parity**: a text search of the 10 Microsoft pages for packet timestamping for the words pulse, PPS, GPIO and adjust found no line | No step |
| Software timestamps (`*SoftwareTimestamp`) | Not offered. **Upstream** calls `skb_tx_timestamp` (`aq_nic.c:941`), which is a function of Linux, not of the chip | No step |
| The frame type filter for PTP in Ethernet frames (`hw_atl_b0_hw_fl2_set`, `hw_atl2_hw_fl2_set`) | The **Hardware layer** has the functions. The **Miniport layer** does not call them | No step: see the differences |

## Step 6: MACsec

The result of this step is a record, not code: MACsec is not in **Parity**.

**Upstream** has a MACsec offload: `aq_macsec.c`, `aq_macsec.h` and the folder `macsec`, which are compiled only with `CONFIG_MACSEC` of Linux. Linux gives the keys and the secure channels to the driver through its `struct macsec_ops` (`aq_macsec.h:120`), and `aq_nic.c` calls the offload at four places (`:212`, `:259`, `:330`, `:380`). The driver gives the data to the firmware with the operation `send_macsec_req` (`aq_hw.h`).

**Parity** has a feature only if Windows can use it through its network driver interface. A text search for "macsec", "802.1ae" and "8021ae", with no difference between capital and small letters, found no such interface:

| Searched | Size | Result |
|---|---|---|
| Microsoft's network driver pages: the folder `windows-driver-docs-pr/network` of `MicrosoftDocs/windows-driver-docs` at `9b24163ddfe7` (2026-12-03) | 2,467 pages | 1 page: `registering-ndis-qos-capabilities.md` |
| Microsoft's reference pages for the headers `ndis`, `ntddndis` and the 9 `nbl` headers: `MicrosoftDocs/windows-driver-docs-ddi` at `7515063cea4c` (2026-07-21) | 873 pages | 1 page: `ns-ntddndis-_ndis_qos_capabilities.md` |
| The headers of the WDK 10.0.26100.0, folders `km` and `shared` | 896 files | 1 line: `ntddndis.h:6438`, `NDIS_QOS_CAPABILITIES_MACSEC_BYPASS_SUPPORTED` |

The three results are the same thing, one flag of the QoS capabilities: "the network adapter supports the ability to bypass media access control security (MACsec) processing". No request, status or structure gives a key or a secure channel to a miniport driver.

| Part of **Upstream** | State in the **Port** |
|---|---|
| `aq_macsec.c`, `aq_macsec.h`, the folder `macsec` | Not in the **Port**: `tools/port_spec.py` does not name them in `UPSTREAM_FILES` |
| The operation `send_macsec_req` of the firmware tables | A rule of `tools/port_spec.py` removes it |
| The MACsec messages of the firmware (`struct macsec_msg_fw_request` and the types near it in `hw_atl_utils.h`), and the member `send_macsec_req` of `struct aq_fw_ops` | In the **Hardware layer**, as text of **Upstream** that no function uses |

If a later Windows version gets an interface for a MACsec offload, this step starts again.

## The first hardware test day

The procedure, with the commands, is [HARDWARE-TEST.md](HARDWARE-TEST.md): prepare the test machine, sign the package, read the IDs, install, link, traffic, stop and start.

## Checks that are still missing

| Missing check | Why it matters |
|---|---|
| A run of the driver on an adapter | The **Port** is **Build-proven** only. No code of it was run, on ARM64 or on x64 |
| The interrupt type that Windows gives the adapter | The chip gets a different mode for line, MSI and MSI-X (`hw_atl_b0.c`, `aq_hw_atl_igcr_table_`). The driver reads the type from the PCI capabilities (`AqIrqType` in `src/miniport/adapter.c`); no test proved that function |
| The order of the RX descriptor reads on ARM64 | `hw_atl_b0_hw_ring_rx_receive` reads the status of a descriptor and then its type and its length, with no memory barrier between the reads. **Upstream** has the same text. No test proved that the later reads always give the new values on ARM64. A frame that is shorter than 14 bytes or longer than the frame size setting makes the driver drop the frame and count it in `RxErrors` (`AqRxAdd` in `src/miniport/receive.c`) |
| The interrupt message that Windows gives for a vector of the chip | The driver handles the message n as the vector n (`AqMessageIsr`, `AqDpc` in `src/miniport/interrupt.c`). No page of Microsoft that was read says how the message numbers relate to the MSI-X table of the adapter. If they differ, a receive queue other than 0 can stop. With `*RSS` = 0 the driver uses one vector |
| The hash value of the chip against the hash of Microsoft's RSS definition | The driver gives the key of Windows to the chip as bytes in the order of **Upstream** (`rss.c`). No source proves that `rss_hash` is then the value that Windows calculates. Until a test on hardware compares the two, the driver does not give the value to Windows |
| The frame types for which the chip calculates the RSS hash | On **Atlantic 1**, **Upstream** writes one control value (`hw_atl_b0_hw_init_rx_rss_ctrl1`) and proves only that the types 4 and 5 of a descriptor are a hash with the ports. The driver tells Windows "TCP on IPv4" and "TCP on IPv6", and it cannot switch one type off when Windows does not name it. On **Atlantic 2** the driver writes the type register, and only the names of the bits in **Upstream** tell their function |
| The descriptor that has the checksum result of a frame in more than one buffer | No source says it, so the driver reports no checksum result for such a frame |
| Large send and checksum on the chip with the headers that the driver makes | The header changes come from the Linux and Microsoft sources, not from a test. The first test must send large frames on IPv4 and IPv6 and capture them on the other machine |
| IP options and IPv6 extension headers with the offloads of the chip | The driver tells Windows that it cannot do these. Microsoft's page for large send version 2 lists them as necessary for that offload |
| A wake of a real computer | The firmware must keep the link and make the wake signal while the adapter is in D3, and the bus of the machine must carry the signal. The driver reports D3 as the lowest state for a wake (`AqPowerCapabilities` in `src/miniport/power.c`); Microsoft's page for "D3 on disconnect" says that this value must agree with `DeviceWake` of the bus driver, and no machine was read |
| The directions of `AQ_NIC_FC_RX` and `AQ_NIC_FC_TX` | **Upstream** gives them to Linux as `rx_pause` and `tx_pause` (`aq_ethtool.c:780`), and the driver gives them to Windows as "receive" and "send". In the chip, `AQ_NIC_FC_RX` switches `rpb_rx_xoff_en_per_tc` (`hw_atl_b0.c:130`). No test with a capture proved which pause frames the adapter sends and obeys |
| What the firmware does with a new flow control or speed setting while the link is up | `OID_GEN_LINK_PARAMETERS` calls `set_flow_control` and `set_link_speed` as **Upstream** does. No source says if the link starts a new negotiation |
| A call of `NdisMPauseComplete` before `MiniportPause` returns | A different processor can complete the pause between the last count of `AqPause` and its `return NDIS_STATUS_PENDING` (`src/miniport/adapter.c`). Microsoft's page for `NdisMPauseComplete` does not say if this is permitted |
| The firmware version of a real adapter | It selects the firmware 1.x or the 2.x interface; the first test runs only one of them |
| If the port of the ARM64 test machine carries PCIe | The adapter is a PCIe device behind Thunderbolt or USB4 |
| If Windows has an interface for the receive filters of **Upstream** (`aq_filters.c`: a filter for one protocol, address or VLAN, which Linux sets with `ethtool`) | **Parity** has each feature that Windows can use. No step has these filters, and no search was made |
| A timestamp on a real adapter | No timestamp was read. The first PTP test must compare a send and a receive timestamp with those of the link partner |
| If **Atlantic 1** gives one send timestamp for each frame of the PTP send ring | The driver, as **Upstream**, gives the timestamps to the frames in the order of the sends (`AqPtpTxReclaim` in `src/miniport/ptp.c`). The comment at `aq_main.c:103` says: "Hardware adds the Timestamp for PTPv2 802.AS1 and PTPv2 IPv4 UDP". No source says that a frame for the UDP port 320 or an IPv6 frame also gets a timestamp, or that "802.AS1" means each frame with the type `0x88F7`. If one frame gets no timestamp, each later timestamp goes to the frame before its own. That stops only when no PTP frame is sent for 1 to 2 seconds (**Upstream**: 10 seconds, `aq_ptp.c:262`) |
| If the **Atlantic 2** chip makes an interrupt when it writes a send timestamp into a descriptor | No source. `hw_atl_b0.c:745` takes the write-back command out of such a frame ("The only DD+TS is required"). With no interrupt, a send timestamp comes to Windows up to one second late |
| The number of interrupt messages that Windows gives | PTP needs one message more than the receive queues. The INF asks for 8 (`MessageNumberLimit`). With one message, PTP stays off |
| The interrupt message of the PTP vector | The same open point as for the receive queues: the driver handles the last message as the last vector of the chip. If they differ, the PTP rings get no interrupt: a send timestamp comes only with the service timer, and no frame of the PTP receive ring goes to Windows |
| The clock value after a start of the chip | Windows reads the clock again and again, so a new start value must not break it; no page of Microsoft that was read says what a driver must do when the clock starts again (**Atlantic 2**: at each start of the chip). No source says what value the clock of **Atlantic 1** has after `aq_fw3x_enable_ptp` |
| A program on Windows that shows the timestamps | No page of Microsoft that was read names one. Without it, the PTP test of [HARDWARE-TEST.md](HARDWARE-TEST.md) proves only that traffic moves with the keyword 1 |
| The memory barriers of the PTP code on ARM64 | `src/hw/aq_compat.h` makes `wmb()` and `dma_rmb()` of Linux with `KeMemoryBarrier`. No test on ARM64 hardware proved that this is sufficient for the descriptor writes |
| A run on an **Atlantic 2** adapter | Its reset, its firmware interface and its receive filters are different code from **Atlantic 1** |
| MACsec in Microsoft's pages and headers for programs (user mode), and in the reference pages of other driver headers | Not searched. The search of step 6 has the network driver pages, the reference pages of 11 NDIS headers, and the kernel headers of the WDK |
| If Windows has a driver interface for these functions of **Upstream**: the temperature of the adapter (`get_phy_temp`, `get_mac_temp`, `hw_get_mac_temp`), the LED control (`led_control`, `aq_ethtool.c:390`), the loopback modes (`set_phyloopback`, `aq_nic.c:1394`; `hw_set_loopback`), the data of a module (`read_module_eeprom`, `hw_read_module_eeprom`, `aq_ethtool.c:986`), the register dump (`hw_get_regs`) | Rules of `tools/port_spec.py` remove these operations from the firmware tables and the chip tables. No step has them, and no search was made |
| Marvell's download page | It returned HTTP 403. The Microsoft Update Catalog has no ARM64 Marvell AQtion driver in the first result page of the `DEV_00B1` and `DEV_04C0` searches (38 AMD64, 12 x86) |
| Attestation signing for ARM64 | Needed only for a later release with Secure Boot on |

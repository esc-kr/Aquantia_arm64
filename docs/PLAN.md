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
| Steps 1 to 4 are **Build-proven**: the driver builds for ARM64 and x64 with zero warnings, and the INF passes InfVerif | Workflow `build`, jobs "Driver ARM64" and "Driver x64" |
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
    adapter.c                   initialize, halt, pause, restart, shutdown, PnP event, hang check, reset
    oid.c                       OID requests
    send.c                      send path, send cancel, send completion, checksum and large send
    receive.c                   receive queues, receive indication, return of buffers
    interrupt.c                 interrupt and deferred work, one vector for each receive queue
    link.c                      link state to Windows, service timer
    offload.c                   settings of the registry, offload capabilities and offload OIDs
    rss.c                       RSS capabilities and the RSS OID
    power.c                     power states, wake-on-LAN capabilities and OIDs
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
| Hang check, reset, shutdown | Report a TX ring that does not move, restart the chip, and switch the interrupts off at shutdown |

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
| `aq_phy.c` | Not in the **Port**. For a chip with a twisted-pair port, **Upstream** calls `aq_phy_init` (`aq_nic.c:446`). For AQC111 and AQC112, which have the quirk `AQ_NIC_QUIRK_BAD_PTP` (`src/hw/hw_atl_b0.c`), it then calls `aq_phy_disable_ptp` (`aq_nic.c:455`); its comment says that PTP is "known to cause datapath problems" on those chips | Before the first test of such a chip. AQC100 has the media type fibre |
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
| PTP on Atlantic 2 | `tools/port_spec.py` removes the PTP clock start from `hw_atl2_hw_reset` and the PTP ring branch from the two ring init functions | Step 5 |
| Receive filters of Atlantic 2 for one protocol, address or VLAN (`hw_atl2_hw_fl2_set`, `_fl3l4_set`, `_vlan_set`, `hw_atl2.c:1381-1596`) | Not in the **Port**. The same filters of Atlantic 1 are also not there | No step yet. See the missing checks |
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
| Interrupt messages | One for each receive queue. The link state is read one time in each second | Also one for the link state and one for PTP (`aq_nic.c:66`) |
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
| A failed start at the return to D0 | `atl_resume_common` gives the error to Linux, and it calls `aq_nic_deinit` with `link_down` (`aq_pci_func.c:428`) | Microsoft's page of `OID_PNP_SET_POWER` has no status for a failure. The driver tells the firmware to drop the link in the same way, completes the request with success, and the service work starts the chip one more time (`AqServiceWork` in `link.c`) |
| The wake modes after a failed start | `aq_suspend_common` calls `aq_nic_deinit` and `aq_nic_set_power` in each case (`aq_pci_func.c:392`) | Only when the chip was up (`AqSetPower` in `power.c`, `AqNicDown` in `adapter.c`): a chip that did not start gets no wake modes |

### Not in step 4

| Item | State | When |
|---|---|---|
| Energy-efficient Ethernet (`set_eee_rate`, `get_eee_rate`; Windows has the keyword `*EEE`) | The rules remove these operations from the firmware tables | No step |
| Wake in the S0 low power idle state (`*ModernStandbyWoLMagicPacket`) | Not in the INF. Microsoft's default is 0 | No step |
| Wake patterns, ARP offload and NS offload in a low power state | **Upstream** has none: `AQ_NIC_WOL_MODES` is `WAKE_MAGIC` and `WAKE_PHY` | Not in **Parity** |
| The reason of a wake (`NDIS_STATUS_PM_WAKE_REASON`) | The driver does not report the capability. **Upstream** reads no wake reason | Not in **Parity** |

## Step 5: PTP

**Upstream**: `hw_atl_b0.c:1232-1440`, `aq_fw3x_enable_ptp` (`hw_atl_utils_fw2x.c:447`), and `aq_ptp.c`. Windows side: NDIS packet timestamping, which starts at NDIS 6.82.

## Step 6: MACsec

Only if Windows has an interface for it. See the missing checks.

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
| A run on an **Atlantic 2** adapter | Its reset, its firmware interface and its receive filters are different code from **Atlantic 1** |
| A text search of Microsoft's network driver docs for MACsec | Only the page names were searched (0 of 2,469 have "macsec") |
| Marvell's download page | It returned HTTP 403. The Microsoft Update Catalog has no ARM64 Marvell AQtion driver in the first result page of the `DEV_00B1` and `DEV_04C0` searches (38 AMD64, 12 x86) |
| Attestation signing for ARM64 | Needed only for a later release with Secure Boot on |

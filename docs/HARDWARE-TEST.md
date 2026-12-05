# The first test on hardware

Words in bold are defined in [GLOSSARY.md](../GLOSSARY.md).

The **Port** is **Build-proven** only. It was never run on an adapter. This procedure is the way from **Build-proven** to **Complete** for the **Minimum data path** on **Atlantic 1** and on **Atlantic 2**.

Do each step in order. Stop at the first step that fails, and record what the table at the end asks for.

## What you need

| Item | Detail |
|---|---|
| ARM64 test machine | With a PCIe path to the adapter. Not a machine with data that you need: the driver runs in the kernel and was never run before |
| The adapter | The install file has one device ID: `PCI\VEN_1D6A&DEV_00B1` (AQC100). For an adapter with a different ID, see "A different device ID" |
| Driver package | The artifact `atlantic-ARM64` of the GitHub Actions workflow `build`: the folder `atlantic` with `atlantic.sys`, `atlantic.inf`, `atlantic.cat`. The package is not signed |
| Signing tools | `MakeCert`, `SignTool` and `CertMgr`. They come with the Windows SDK and the WDK, in the `bin` folder of the Windows Kits |
| Link partner | A second machine with `iperf3`, and a cable or module that fits the adapter |
| Kernel debugger (optional) | The driver writes one line at start: device ID, revision, firmware version, interrupt type (`src/miniport/adapter.c`, `AqInitializeEx`). The line has the level `DPFLTR_INFO_LEVEL` of the component `IHVNETWORK`. To see it, give this command in the debugger before the driver starts: `ed Kd_IHVNETWORK_Mask 0x8` |

## 1. Prepare the test machine (one time)

1. Switch Secure Boot off in the firmware settings of the machine.
2. In a command prompt with administrator rights:

   ```
   Bcdedit.exe -set TESTSIGNING ON
   ```

3. Restart the machine.

If `Bcdedit` answers "The value is protected by Secure Boot policy", Secure Boot is still on. The Microsoft page says that BitLocker can also prevent this change.

Sources: Microsoft, "The TESTSIGNING boot configuration option" (`windows-driver-docs-pr/install/the-testsigning-boot-configuration-option.md`), and "Reading and filtering debugging messages" (`windows-driver-docs-pr/debugger/`) for the debugger command.

## 2. Sign the package

On the machine that has the Windows SDK tools, in the folder `atlantic` of the package:

```
makecert -r -pe -ss PrivateCertStore -n CN=AquantiaArm64(Test) -eku 1.3.6.1.5.5.7.3.3 AquantiaArm64Test.cer
SignTool sign /v /fd sha256 /s PrivateCertStore /n AquantiaArm64(Test) /t http://timestamp.digicert.com atlantic.cat
```

On the test machine, with administrator rights, add the certificate to the two stores:

```
certmgr /add AquantiaArm64Test.cer /s /r localMachine root
certmgr /add AquantiaArm64Test.cer /s /r localMachine trustedpublisher
```

Do not change `atlantic.sys` or `atlantic.inf` after the build: the catalog file holds their hashes.

Sources: Microsoft, "Creating test certificates", "Test-signing a catalog file", "Installing test certificates" (`windows-driver-docs-pr/install/`), and "SignTool" (`windows-driver-docs-pr/devtest/signtool.md`) for `/fd`.

## 3. Read the IDs of the adapter

Connect the adapter. Then:

```
Get-PnpDevice -PresentOnly | Where-Object InstanceId -like 'PCI\VEN_1D6A*' | Format-List FriendlyName, InstanceId, Status
```

Record the hardware ID (`VEN_1D6A&DEV_xxxx`) and the revision (`REV_xx`) from the `InstanceId`. Then, with that `InstanceId`:

```
pnputil /enum-devices /instanceid "<InstanceId>" /drivers
```

If no device with `VEN_1D6A` is in the list, the machine does not give the adapter a PCIe path. This is one of the missing checks of [PLAN.md](PLAN.md). Stop here.

## 4. Install the driver

```
pnputil /add-driver atlantic.inf /install
```

| Result | Meaning |
|---|---|
| The adapter is in Device Manager with no yellow mark | The driver started. `AqInitializeEx` (`src/miniport/adapter.c`) returns success only after the chip reset, the firmware start, the read of the MAC address, the interrupt registration, and the chip start |
| Yellow mark | The driver did not start. Record the code that Device Manager shows |
| Bug check (blue screen) | Record the stop code and its four parameters. Disconnect the adapter, start the machine, and remove the driver (step 9) |

## 5. Link

Connect the cable to the link partner.

```
Get-NetAdapter | Format-List Name, InterfaceDescription, Status, LinkSpeed, MacAddress
```

Expected: `Status` is `Up` and `LinkSpeed` is the speed of the link partner. The driver reads the link state one time in each second. Do this again at each speed that the link partner has.

## 6. Traffic

1. `ping` the link partner, and `ping` the test machine from the link partner.
2. `iperf3` in the two directions, 60 seconds each.
3. `Get-NetAdapterStatistics` before and after: the packet and byte counts must grow. They come from the firmware and change one time in each second.

### Offloads, jumbo frames and RSS

Step 3 of the plan added these, and they are on after the install. If traffic does not move in the test above, switch them off, and test again. `NAME` is the name that `Get-NetAdapter` shows.

```
Set-NetAdapterAdvancedProperty -Name NAME -RegistryKeyword '*RSS' -RegistryValue 0
Disable-NetAdapterLso -Name NAME
Disable-NetAdapterChecksumOffload -Name NAME
```

Then switch them on one at a time, and do the traffic test after each one:

| Function | Switch on | Test |
|---|---|---|
| Checksum offload | `Enable-NetAdapterChecksumOffload -Name NAME` | `iperf3` with TCP and with UDP (`-u`), on IPv4 and on IPv6, in the two directions. Capture on the link partner: the checksums of the frames from the test machine must be correct |
| Large send | `Enable-NetAdapterLso -Name NAME` | `iperf3` with TCP from the test machine, on IPv4 and on IPv6. Capture on the link partner: each frame must have the correct lengths and checksums, and no frame must be longer than the MTU |
| Jumbo frames | `Set-NetAdapterAdvancedProperty -Name NAME -RegistryKeyword '*JumboPacket' -RegistryValue 9014`, and the same frame size on the link partner | `ping -f -l 8972` in the two directions, then `iperf3` |
| RSS | `Set-NetAdapterAdvancedProperty -Name NAME -RegistryKeyword '*RSS' -RegistryValue 1` | `Get-NetAdapterRss -Name NAME` shows the queues and the processors. `iperf3 -P 8` to the test machine: more than one processor must have load, and no stream must stop |

The debug output of the driver has one line with the number of interrupt messages and the number of receive queues. Record it.

### Flow control and wake-on-LAN

Step 4 of the plan added these. Do these tests after the traffic test passes.

| Function | State after the install | Test |
|---|---|---|
| Flow control | On in the two directions, with two exceptions. With the firmware 1.x interface it is always off. With kernel debugging on, NDIS gives the driver the value 0 for `*FlowControl` (Microsoft, "Enumeration Keywords"), so it is off. Off: `Set-NetAdapterAdvancedProperty -Name NAME -RegistryKeyword '*FlowControl' -RegistryValue 0` | If the link does not come up, or traffic stops under load, set the value 0 and test again. With the value 3, record the flow control state that the link partner shows for its port |
| Wake on a magic packet | On. `Get-NetAdapterPowerManagement -Name NAME` shows the setting | `powercfg /devicequery wake_armed` must list the adapter. Put the test machine to sleep. Send a magic packet with the address of the adapter from the link partner: the machine must wake, and `powercfg /lastwake` must name the adapter. Then do the traffic test again |
| Sleep and wake with no wake mode | Set `*WakeOnMagicPacket` to 0 with `Set-NetAdapterAdvancedProperty` | Put the test machine to sleep and wake it with the keyboard. The link must come back, and traffic must move |
| Sleep on disconnect | Off. On: `Set-NetAdapterAdvancedProperty -Name NAME -RegistryKeyword '*DeviceSleepOnDisconnect' -RegistryValue 1` | Do this test last. Remove the cable, wait one minute, and connect the cable: the link must come back. If it does not, disable and enable the adapter in Device Manager, and set the value 0 |

### PTP hardware timestamps

Step 5 of the plan added these. They are off after the install. Do this test after the tests above pass.

1. Record the PTP line of the debug output of the driver: keyword, "adapter can", "on", vector.
2. `Set-NetAdapterAdvancedProperty -Name NAME -RegistryKeyword '*PtpHardwareTimestamp' -RegistryValue 1`. The adapter starts again.
3. Record the PTP line again. With "on" = 1, the adapter can have fewer receive queues if Windows gave no spare interrupt message: 4 and not 8 with 8 messages.
4. Do the traffic test again. With PTP on, the chip has one more receive ring and one more send ring. An **Atlantic 1** chip also has a third ring, for the send timestamps.

This test proves only that traffic moves with PTP on. No program that shows the timestamps is named here: see "Checks that are still missing" in [PLAN.md](PLAN.md). If you have a PTP program for Windows and a link partner with PTP, record the offset that the program reports.

If traffic stops with the keyword 1, set it to 0, and record the step.

## 7. Stop and start

Do each of these while `iperf3` runs, then make sure that traffic moves again:

| Action | Expected |
|---|---|
| `Disable-NetAdapter`, then `Enable-NetAdapter` | The adapter stops and starts. Traffic moves again |
| Pull the cable out, wait 5 seconds, put it back | `Status` changes to `Disconnected` and back to `Up`. Traffic moves again |
| Sleep, then wake (if the machine has sleep) | Traffic moves again after the wake |
| Pull the adapter out (Thunderbolt or USB4 only) | No bug check. The adapter goes out of Device Manager |

## 8. A different device ID

A device ID comes into the install file only after a test on that real device ([PLAN.md](PLAN.md), "Decisions", row "Device list"). For the test itself:

1. Make sure that the ID is in the table `hw_atl_boards` of `src/hw/aq_pci_func.c`. For an ID that is not there, `AqInitializeEx` fails. The table has the **Atlantic 1** chips of revision B0 and B1, and the 8 **Atlantic 2** IDs (for example `DEV_04C0`, AQC113).
2. Add one line for the ID to `[Devices.NT$ARCH$.10.0...16299]` in `src/atlantic.inx`, on a branch.
3. Push the branch. The workflow `build` makes a new package.

For a chip with a twisted-pair port, **Upstream** calls `aq_phy_init` (`aq_nic.c:446`). The **Port** does not have `aq_phy.c` yet ([PLAN.md](PLAN.md), "Not in step 1"). In the table `hw_atl_boards`, only the D100, AQC100 and AQC100S entries have the media type fibre (`hw_atl_b0_caps_aqc100` in `src/hw/hw_atl_b0.c`).

## 9. Remove the driver

```
pnputil /enum-drivers /class Net
pnputil /delete-driver oemNN.inf /uninstall
```

Use the `oemNN.inf` name that the first command shows for `atlantic.inf`.

## Not proven without hardware

Look at these first when a step fails.

| Topic | Where | Why it is not proven |
|---|---|---|
| Interrupt message numbers | `AqMessageIsr` in `src/miniport/interrupt.c` | The driver handles the interrupt message n as the vector n of the chip. If Windows numbers the messages differently, a receive queue other than 0 stops. `*RSS` = 0 uses one vector |
| Headers of a large send frame | `AqTxLsoHeaders` in `src/miniport/send.c` | The driver changes four header fields to the values of Linux ([PLAN.md](PLAN.md), "The headers of a large send frame"). A wrong field gives frames that the link partner drops |
| RSS hash of the chip | `src/miniport/rss.c` | The driver does not give the hash value to Windows, because no source proves that it is the hash of Microsoft's definition. A test must compare the two before that changes |
| Interrupt type (line, MSI or MSI-X) | `AqIrqType` in `src/miniport/adapter.c` | The chip needs a different mode for each type, and NDIS reports only "message based". The driver reads the type from the PCI capabilities. A wrong type gives no interrupts: link comes up and no frame moves |
| Wake from D3 | `AqSetPower` in `src/miniport/power.c` | The firmware gets the wake modes, and NDIS arms the bus. No source proves that the bus of the test machine carries the wake signal, or that D3 is a state from which this adapter can wake that machine |
| Pause frame directions | `AqPauseFunctions` in `src/miniport/link.c` | The driver names the two directions as **Upstream** names them for Linux. A capture on the link partner must show which pause frames the adapter sends |
| Firmware interface | `hw_atl_utils_initfw` in `src/hw/hw_atl_utils.c` | The firmware version selects the 1.x or the 2.x interface. One adapter runs only one of them |
| **Atlantic 2** | `src/hw/hw_atl2*.c` | A different reset, a different firmware interface, and receive filters that go through the action resolver table of the chip. A test on **Atlantic 1** proves none of them |
| Frame length | `AqReceive` in `src/miniport/receive.c` | The driver gives Windows the length that the **Hardware layer** reports. Compare the length of a received frame with the length that the link partner sent |
| Receive with few free buffers | `AqReceive`, flag `NDIS_RECEIVE_FLAGS_RESOURCES` | It occurs only under load |
| PTP | `src/miniport/ptp.c` | No timestamp was read from a chip. On **Atlantic 1** the send timestamps come in a ring of their own, in the order of the sends; if the chip gives no timestamp for one frame, the next timestamps go to the wrong frames until no PTP frame is sent for 1 to 2 seconds. On **Atlantic 2** the driver does not poll for a send timestamp: it can come to Windows up to one second late |
| Start of the chip again | `AqRestartCheck` in `src/miniport/adapter.c` | The service work starts the chip again when the send ring does not move for 3 periods of the service timer, or when the start after a sleep failed. No step of this page makes one of the two cases |
| ARM64 | All files | The ARM64 build is compiled and linked in GitHub Actions. No ARM64 code was run |

## What to record

| Item | Source |
|---|---|
| Hardware ID and revision | Step 3 |
| Firmware version, interrupt type (1 = line, 2 = MSI, 3 = MSI-X), number of interrupt messages, number of receive queues | The start line of the driver in the kernel debugger |
| Windows version and build of the test machine | `winver` |
| The last step that passed | This document |
| For a failure: the Device Manager code or the stop code with its parameters | Steps 4 to 7 |
| `iperf3` results in the two directions, and the link speed | Step 6 |

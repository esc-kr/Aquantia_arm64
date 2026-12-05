# SPDX-License-Identifier: GPL-2.0-only
"""What tools/port.py takes from Upstream, and each change that it makes.

A part is one of:
  ("text", text)                 text of the Port, not from Upstream
  ("lines", file, first, last)   lines of an Upstream file, unchanged
  ("whole", file)                an Upstream file after its header comment
  ("funcs", file, names)         function definitions, unchanged
  ("protos", file, names)        the prototypes of those functions

A rule is (kind, old, new, count, reason):
  "lit"   old is text; white space in it matches any white space
  "re"    old is a regular expression; ^ and $ match at each line
  "res"   as "re", and "." also matches a line end
The tool stops if a rule does not match exactly "count" times.
"""

PIN = "13b364c765e69db1f8446399d8db0b331c23b50c"
BASE = "drivers/net/ethernet/aquantia/atlantic"

UPSTREAM_FILES = """
aq_cfg.h aq_common.h aq_hw.h aq_hw_utils.c aq_hw_utils.h aq_nic.c aq_nic.h
aq_ring.c aq_ring.h aq_rss.h aq_utils.h aq_vec.c aq_pci_func.c aq_pci_func.h
aq_ptp.h
hw_atl/hw_atl_b0.c hw_atl/hw_atl_b0.h hw_atl/hw_atl_b0_internal.h
hw_atl/hw_atl_llh.c hw_atl/hw_atl_llh.h hw_atl/hw_atl_llh_internal.h
hw_atl/hw_atl_utils.c hw_atl/hw_atl_utils.h hw_atl/hw_atl_utils_fw2x.c
hw_atl2/hw_atl2.c hw_atl2/hw_atl2.h hw_atl2/hw_atl2_internal.h
hw_atl2/hw_atl2_llh.c hw_atl2/hw_atl2_llh.h hw_atl2/hw_atl2_llh_internal.h
hw_atl2/hw_atl2_utils.c hw_atl2/hw_atl2_utils.h hw_atl2/hw_atl2_utils_fw.c
"""

# Rules that more than one file uses.

POLL = "The Microsoft compiler has no macro that gives a value; see aq_compat.h."


def poll_rules(with_result, without_result):
    rules = []
    if with_result:
        rules.append((
            "re", r"(\w+) = readx_poll_timeout_atomic\(",
            r"aq_readx_poll_timeout_atomic(\1, ", with_result, POLL))
    if without_result:
        rules.append((
            "re", r"^(\t+)readx_poll_timeout_atomic\(",
            r"\1aq_readx_poll_timeout_atomic_void(", without_result, POLL))
    return rules


PACKED = [(
    "res", r"^struct __packed (\w+) \{\n(.*?)^\};$",
    r"#pragma pack(push, 1)\nstruct \1 {\n\2};\n#pragma pack(pop)", None,
    "__packed is a GCC attribute. #pragma pack(1) gives the same layout.")]


def packed(count):
    kind, old, new, _count, why = PACKED[0]
    return [(kind, old, new, count, why)]


C_INCLUDES = """
#include "aq_hw.h"
#include "hw_atl_llh.h"
#include "hw_atl_llh_internal.h"
"""

# The adapter firmware reads and writes these structures. The numbers are
# those of the Linux layout; tools/layout_check.py compares them with clang.

LAYOUT_NOTE = """
/*
 * The Port: these structures must have the layout that Linux gives them,
 * because the firmware of the adapter reads and writes them. The numbers
 * are from the Upstream header on Linux (tools/layout_check.py). The build
 * stops if the Microsoft compiler gives a different size or offset.
 */
"""

A1_LAYOUT = LAYOUT_NOTE + """AQ_STATIC_ASSERT(sizeof(struct hw_atl_utils_mbox_header) == 12);
AQ_STATIC_ASSERT(sizeof(struct hw_atl_stats_s) == 60);
AQ_STATIC_ASSERT(sizeof(struct hw_atl_utils_mbox) == 372);
AQ_STATIC_ASSERT(offsetof(struct hw_atl_utils_mbox, info) == 72);
AQ_STATIC_ASSERT(sizeof(struct hw_atl_utils_fw_rpc) == 88);
AQ_STATIC_ASSERT(sizeof(struct hw_atl_utils_settings) == 156);
"""

A2_LAYOUT = LAYOUT_NOTE + """AQ_STATIC_ASSERT(sizeof(struct fw_interface_in) == 2652);
AQ_STATIC_ASSERT(offsetof(struct fw_interface_in, link_control) == 16);
AQ_STATIC_ASSERT(offsetof(struct fw_interface_in, link_options) == 24);
AQ_STATIC_ASSERT(offsetof(struct fw_interface_in, sleep_proxy) == 40);
AQ_STATIC_ASSERT(offsetof(struct fw_interface_in, pause_quanta) == 2436);
AQ_STATIC_ASSERT(offsetof(struct fw_interface_in, request_policy) == 2648);
AQ_STATIC_ASSERT(sizeof(struct fw_interface_out) == 4096);
AQ_STATIC_ASSERT(offsetof(struct fw_interface_out, version) == 4);
AQ_STATIC_ASSERT(offsetof(struct fw_interface_out, link_status) == 20);
AQ_STATIC_ASSERT(offsetof(struct fw_interface_out, phy_health_monitor) == 1568);
AQ_STATIC_ASSERT(offsetof(struct fw_interface_out, lkp_link_caps) == 1632);
AQ_STATIC_ASSERT(offsetof(struct fw_interface_out, stats) == 1792);
AQ_STATIC_ASSERT(offsetof(struct fw_interface_out, filter_caps) == 1908);
AQ_STATIC_ASSERT(offsetof(struct fw_interface_out, trace) == 2048);
"""

# The interface between the Hardware layer and the Miniport layer.

AQ_HW_H = {
    "out": "aq_hw.h",
    "sources": "aq_hw.h aq_cfg.h aq_common.h aq_rss.h aq_nic.h aq_ring.h "
               "aq_hw_utils.h aq_pci_func.h aq_ptp.h",
    "parts": [
        ("text", """
#ifndef AQ_HW_H
#define AQ_HW_H

#include "aq_compat.h"
"""),
        ("lines", "aq_cfg.h", 12, 84),
        ("lines", "aq_common.h", 19, 75),
        ("lines", "aq_rss.h", 15, 21),
        ("text", """
struct aq_hw_s;
struct aq_hw_caps_s;
struct aq_nic_cfg_s;
struct aq_nic_s;

#include "hw_atl_utils.h"
"""),
        ("lines", "aq_hw.h", 20, 220),
        ("lines", "aq_nic.h", 29, 39),
        ("lines", "aq_nic.h", 41, 80),
        ("lines", "aq_nic.h", 82, 105),
        ("lines", "aq_ring.h", 41, 96),
        ("lines", "aq_ring.h", 98, 130),
        ("lines", "aq_ring.h", 132, 135),
        ("lines", "aq_ring.h", 137, 158),
        ("lines", "aq_ring.h", 160, 164),
        ("lines", "aq_ring.h", 176, 187),
        ("lines", "aq_hw.h", 222, 439),
        ("lines", "aq_hw_utils.h", 19, 41),
        ("lines", "aq_pci_func.h", 16, 21),
        ("lines", "aq_ptp.h", 75, 75),
        ("text", """
int aq_pci_probe_get_hw_by_id(u16 vendor, u16 device, u8 revision,
			      const struct aq_hw_ops **ops,
			      const struct aq_hw_caps_s **caps);

#endif /* AQ_HW_H */
"""),
    ],
    "rules": [
        ("lit", "void __iomem *mmio;", "u8 __iomem *mmio;", 1,
         "The Microsoft compiler has no arithmetic on a pointer to void."),
        ("lit", "struct __packed aq_ring_buff_s {", "struct aq_ring_buff_s {", 1,
         "The structure is not shared with the chip, so the layout is free."),
        ("re", r"^\t+struct aq_rxpage rxdata;\n", "", 1,
         "Linux page data. The Miniport layer keeps its own receive buffers."),
        ("re", r"^\t+struct sk_buff \*skb;\n", "", 1,
         "Linux packet. The Miniport layer keeps its own send records."),
        ("re", r"^\t+struct xdp_frame \*xdpf;\n", "", 1, "Linux XDP, not in the Port."),
        ("re", r"^\tstruct u64_stats_sync syncp;.*\n", "", 2,
         "Linux statistics lock, not in the Port."),
        ("re", r"^\tstruct bpf_prog \*xdp_prog;\n", "", 1, "Linux XDP, not in the Port."),
        ("re", r"^\tstruct xdp_rxq_info xdp_rxq;\n", "", 1, "Linux XDP, not in the Port."),
        ("re", r"^\tcpumask_t affinity_mask;\n", "", 1,
         "Linux processor mask, not in the Port."),
    ],
}

HW_ATL_UTILS_H = {
    "out": "hw_atl_utils.h",
    "sources": "hw_atl/hw_atl_utils.h",
    "parts": [("whole", "hw_atl/hw_atl_utils.h")],
    "rules": packed(30),
}

HW_ATL_LLH_INTERNAL_H = {
    "out": "hw_atl_llh_internal.h",
    "sources": "hw_atl/hw_atl_llh_internal.h",
    "parts": [("whole", "hw_atl/hw_atl_llh_internal.h")],
}

HW_ATL_B0_INTERNAL_H = {
    "out": "hw_atl_b0_internal.h",
    "sources": "hw_atl/hw_atl_b0_internal.h",
    "parts": [("whole", "hw_atl/hw_atl_b0_internal.h")],
    "rules": [
        ("lit", '#include "../aq_common.h"', '#include "aq_hw.h"', 1,
         "The Port has one interface header."),
    ],
}

HW_ATL_B0_H = {
    "out": "hw_atl_b0.h",
    "sources": "hw_atl/hw_atl_b0.h",
    "parts": [("whole", "hw_atl/hw_atl_b0.h")],
    "rules": [
        ("lit", '#include "../aq_common.h"', '#include "aq_hw.h"', 1,
         "The Port has one interface header."),
    ],
}

AQ_HW_UTILS_C = {
    "out": "aq_hw_utils.c",
    "sources": "aq_hw_utils.c",
    "parts": [
        ("text", C_INCLUDES),
        ("funcs", "aq_hw_utils.c", """
            aq_hw_write_reg_bit aq_hw_read_reg_bit aq_hw_read_reg aq_hw_write_reg
            aq_hw_read_reg64 aq_hw_write_reg64 aq_hw_invalidate_descriptor_cache
            aq_hw_err_from_flags aq_hw_num_tcs aq_hw_q_per_tc
        """),
    ],
    "rules": poll_rules(0, 1),
}

AQ_PCI_FUNC_C = {
    "out": "aq_pci_func.c",
    "sources": "aq_pci_func.c",
    "parts": [
        ("text", """
#include "aq_hw.h"
#include "hw_atl_b0.h"
#include "hw_atl2.h"
"""),
        ("lines", "aq_pci_func.c", 58, 94),
        ("funcs", "aq_pci_func.c", "aq_pci_probe_get_hw_by_id"),
    ],
    "rules": [
        ("re", r"^\t\{ AQ_DEVICE_ID_\w+,\tAQ_HWREV_1,.*\n", "", 5,
         "Revision A0 chips: their operations (hw_atl_a0.c) are not in the Port."),
        ("lit", "static int aq_pci_probe_get_hw_by_id(struct pci_dev *pdev,",
         "int aq_pci_probe_get_hw_by_id(u16 vendor, u16 device, u8 revision,", 1,
         "The Miniport layer reads the three numbers from the PCI configuration."),
        ("lit", "pdev->vendor", "vendor", 1, "See the function parameters."),
        ("lit", "pdev->device", "device", 1, "See the function parameters."),
        ("lit", "pdev->revision", "revision", 1, "See the function parameters."),
        ("lit", "int i;", "unsigned int i;", 1,
         "The Microsoft compiler reports a compare of signed with unsigned."),
    ],
}

HW_ATL_UTILS_C = {
    "out": "hw_atl_utils.c",
    "sources": "hw_atl/hw_atl_utils.c",
    "parts": [
        ("text", C_INCLUDES),
        ("text", A1_LAYOUT),
        ("lines", "hw_atl/hw_atl_utils.c", 20, 65),
        ("funcs", "hw_atl/hw_atl_utils.c", """
            hw_atl_utils_initfw hw_atl_utils_soft_reset_flb
            hw_atl_utils_soft_reset_rbl hw_atl_utils_soft_reset
            hw_atl_utils_fw_downld_dwords hw_atl_utils_write_b1_mbox
            hw_atl_utils_write_b0_mbox hw_atl_utils_fw_upload_dwords
            hw_atl_write_fwcfg_dwords hw_atl_write_fwsettings_dwords
            hw_atl_utils_ver_match hw_atl_utils_init_ucp
        """),
        ("lines", "hw_atl/hw_atl_utils.c", 503, 513),
        ("funcs", "hw_atl/hw_atl_utils.c", """
            hw_atl_utils_fw_rpc_call hw_atl_utils_fw_rpc_wait
            hw_atl_utils_mpi_create hw_atl_utils_mpi_read_mbox
            hw_atl_utils_mpi_read_stats hw_atl_utils_mpi_set_speed
            hw_atl_utils_mpi_set_state hw_atl_utils_mpi_get_link_status
            hw_atl_utils_get_mac_permanent hw_atl_utils_mbps_2_speed_index
            hw_atl_utils_hw_chip_features_init hw_atl_fw1x_deinit
            hw_atl_utils_update_stats hw_atl_utils_get_hw_stats
            hw_atl_utils_get_fw_version aq_fw1x_set_wake_magic
            aq_fw1x_set_power hw_atl_utils_get_mpi_mbox_tid
            hw_atl_utils_mpi_get_state hw_atl_utils_mif_cmd_get
            hw_atl_utils_mif_addr_get hw_atl_utils_rpc_state_get
            aq_fw1x_rpc_get
        """),
        ("lines", "hw_atl/hw_atl_utils.c", 1081, 1099),
    ],
    "rules": poll_rules(13, 0) + [
        ("lit", "(val & 0xF0000000) != area,", "(val & 0xF0000000) != (u32)area,", 1,
         "An enum is signed for the Microsoft compiler; the compare is unsigned."),
    ],
}

HW_ATL_UTILS_FW2X_C = {
    "out": "hw_atl_utils_fw2x.c",
    "sources": "hw_atl/hw_atl_utils_fw2x.c",
    "parts": [
        ("text", C_INCLUDES),
        ("lines", "hw_atl/hw_atl_utils_fw2x.c", 21, 65),
        ("lines", "hw_atl/hw_atl_utils_fw2x.c", 85, 93),
        ("funcs", "hw_atl/hw_atl_utils_fw2x.c", """
            aq_fw2x_init aq_fw2x_deinit link_speed_mask_2fw2x_ratemask
            eee_mask_to_fw2x aq_fw2x_set_link_speed aq_fw2x_upd_flow_control_bits
            aq_fw2x_upd_eee_rate_bits aq_fw2x_set_state
            aq_fw2x_update_link_status aq_fw2x_get_mac_permanent
            aq_fw2x_update_stats aq_fw2x_renegotiate aq_fw2x_mbox_get
            aq_fw2x_rpc_get aq_fw2x_settings_get aq_fw2x_state_get
            aq_fw2x_state2_get aq_fw2x_set_downshift aq_fw2x_set_media_detect
            aq_fw2x_set_wol aq_fw2x_set_power aq_fw3x_enable_ptp
            aq_fw2x_set_flow_control aq_fw2x_get_flow_control
        """),
        ("lines", "hw_atl/hw_atl_utils_fw2x.c", 785, 812),
    ],
    "rules": poll_rules(3, 1) + [
        ("re", r"^\t\.(get_phy_temp|set_eee_rate|get_eee_rate|"
               r"send_fw_request|"
               r"led_control|set_phyloopback|"
               r"adjust_ptp|get_link_capabilities|send_macsec_req|"
               r"read_module_eeprom)\s*= aq_fw\w+,\n", "", 10,
         "These firmware operations come with later steps of the plan."),
    ],
}

HW_ATL_B0_C = {
    "out": "hw_atl_b0.c",
    "sources": "hw_atl/hw_atl_b0.c",
    "parts": [
        ("text", C_INCLUDES + """
#include "hw_atl_b0.h"
#include "hw_atl_b0_internal.h"
"""),
        ("lines", "hw_atl/hw_atl_b0.c", 21, 113),
        ("funcs", "hw_atl/hw_atl_b0.c", """
            hw_atl_b0_hw_reset hw_atl_b0_set_fc hw_atl_b0_tc_ptp_set
            hw_atl_b0_hw_qos_set
            hw_atl_b0_hw_rss_hash_set hw_atl_b0_hw_rss_set
            hw_atl_b0_hw_offload_set hw_atl_b0_hw_init_tx_tc_rate_limit
            hw_atl_b0_hw_init_tx_path
            hw_atl_b0_hw_init_rx_rss_ctrl1 hw_atl_b0_hw_init_rx_path
            hw_atl_b0_hw_mac_addr_set hw_atl_b0_hw_init
            hw_atl_b0_hw_ring_tx_start hw_atl_b0_hw_ring_rx_start
            hw_atl_b0_hw_start hw_atl_b0_hw_tx_ring_tail_update
            hw_atl_b0_hw_ring_tx_xmit hw_atl_b0_hw_ring_rx_init
            hw_atl_b0_hw_ring_tx_init hw_atl_b0_hw_ring_rx_fill
            hw_atl_b0_hw_ring_hwts_rx_fill hw_atl_b0_hw_ring_hwts_rx_receive
            hw_atl_b0_hw_ring_tx_head_update hw_atl_b0_hw_ring_rx_receive
            hw_atl_b0_hw_irq_enable hw_atl_b0_hw_irq_disable
            hw_atl_b0_hw_irq_read
        """),
        ("lines", "hw_atl/hw_atl_b0.c", 1039, 1039),
        ("funcs", "hw_atl/hw_atl_b0.c", """
            hw_atl_b0_hw_packet_filter_set hw_atl_b0_hw_multicast_list_set
            hw_atl_b0_hw_interrupt_moderation_set hw_atl_b0_hw_stop
            hw_atl_b0_hw_ring_tx_stop hw_atl_b0_hw_ring_rx_stop
        """),
        ("lines", "hw_atl/hw_atl_b0.c", 1229, 1230),
        ("funcs", "hw_atl/hw_atl_b0.c", """
            hw_atl_b0_get_ptp_ts hw_atl_b0_rx_extract_ts hw_atl_b0_extract_hwts
            hw_atl_b0_hw_fl3l4_clear hw_atl_b0_hw_fl3l4_set
            hw_atl_b0_hw_fl2_set hw_atl_b0_hw_fl2_clear
        """),
        ("lines", "hw_atl/hw_atl_b0.c", 1780, 1839),
    ],
    "rules": poll_rules(2, 0) + [
        ("re", r"^\t\.(hw_filter_vlan_\w+|hw_get_regs|"
               r"hw_adj_\w+|hw_set_sys_clock|"
               r"hw_ts_to_sys_clock|hw_gpio_pulse|hw_extts_gpio_enable|"
               r"hw_get_sync_ts|hw_set_loopback|"
               r"hw_get_mac_temp|hw_read_module_eeprom)\s*= hw_atl\w+,\n", "", 13,
         "These chip operations are not in the Port (docs/PLAN.md, step 5)."),
        ("re", r"\bIFF_(PROMISC|ALLMULTI|MULTICAST|BROADCAST|UNICAST_FLT)\b",
         r"AQ_IFF_\1", 7,
         "The Windows header ws2ipdef.h gives IFF_BROADCAST and IFF_MULTICAST "
         "other values, so the Port has its own names for the Linux flags."),
        ("lit", "hw_atl_rpfl3l4_cmd_clear(self, location + i);",
         "hw_atl_rpfl3l4_cmd_clear(self, (u8)(location + i));", 1,
         "Narrowing to u8 made explicit; Upstream has the same narrowing."),
        ("lit", "u64 rxcsum =", "u32 rxcsum =", 1,
         "The value is 0 or 1 and goes to u32 parameters; no narrowing."),
        ("lit", "buff->next = aq_ring_next_dx(ring, ring->hw_head);",
         "buff->next = (u16)aq_ring_next_dx(ring, ring->hw_head);", 1,
         "Narrowing to u16 made explicit; a ring has at most 8184 descriptors."),
        ("lit", "self->aq_nic_cfg->tx_itr = hw_atl_b0_timers_table_tx_ [speed_index][1] * 2;",
         "self->aq_nic_cfg->tx_itr = (u16)(hw_atl_b0_timers_table_tx_[speed_index][1] * 2);", 1,
         "Narrowing to u16 made explicit; the table values are below 0x200."),
        ("lit", "self->aq_nic_cfg->rx_itr = hw_atl_b0_timers_table_rx_ [speed_index][1] * 2;",
         "self->aq_nic_cfg->rx_itr = (u16)(hw_atl_b0_timers_table_rx_[speed_index][1] * 2);", 1,
         "Narrowing to u16 made explicit; the table values are below 0x200."),
    ],
}

HW_ATL_LLH_H = {
    "out": "hw_atl_llh.h",
    "sources": "hw_atl/hw_atl_llh.c",
    "auto": "hw_atl/hw_atl_llh.c",
    "before": [("text", """
#ifndef HW_ATL_LLH_H
#define HW_ATL_LLH_H

#include "aq_compat.h"

struct aq_hw_s;
""")],
    "after": [("text", "#endif /* HW_ATL_LLH_H */")],
}

HW_ATL_LLH_C = {
    "out": "hw_atl_llh.c",
    "sources": "hw_atl/hw_atl_llh.c",
    "auto": "hw_atl/hw_atl_llh.c",
    "before": [("text", C_INCLUDES)],
}

# Atlantic 2

A2_C_INCLUDES = C_INCLUDES + """
#include "hw_atl_b0.h"
#include "hw_atl2.h"
#include "hw_atl2_utils.h"
#include "hw_atl2_llh.h"
#include "hw_atl2_internal.h"
#include "hw_atl2_llh_internal.h"
"""

HW_ATL2_H = {
    "out": "hw_atl2.h",
    "sources": "hw_atl2/hw_atl2.h",
    "parts": [("whole", "hw_atl2/hw_atl2.h")],
    "rules": [
        ("lit", '#include "aq_common.h"', '#include "aq_hw.h"', 1,
         "The Port has one interface header."),
    ],
}

HW_ATL2_INTERNAL_H = {
    "out": "hw_atl2_internal.h",
    "sources": "hw_atl2/hw_atl2_internal.h",
    "parts": [("whole", "hw_atl2/hw_atl2_internal.h")],
}

HW_ATL2_LLH_INTERNAL_H = {
    "out": "hw_atl2_llh_internal.h",
    "sources": "hw_atl2/hw_atl2_llh_internal.h",
    "parts": [("whole", "hw_atl2/hw_atl2_llh_internal.h")],
}

HW_ATL2_UTILS_H = {
    "out": "hw_atl2_utils.h",
    "sources": "hw_atl2/hw_atl2_utils.h",
    "parts": [("whole", "hw_atl2/hw_atl2_utils.h")],
    "rules": packed(3) + [
        ("lit", "union __packed {", "union {", 1,
         "The union is inside a structure that has #pragma pack(1)."),
        ("res", r"^\tstruct __packed \{\n(.*?)^\t\} (\w+);$",
         r"#pragma pack(push, 1)\n\tstruct {\n\1\t} \2;\n#pragma pack(pop)", 2,
         "__packed is a GCC attribute. #pragma pack(1) gives the same layout."),
    ],
}

HW_ATL2_UTILS_C = {
    "out": "hw_atl2_utils.c",
    "sources": "hw_atl2/hw_atl2_utils.c",
    "parts": [
        ("text", A2_C_INCLUDES),
        ("lines", "hw_atl2/hw_atl2_utils.c", 14, 32),
        ("funcs", "hw_atl2/hw_atl2_utils.c", """
            hw_atl2_utils_initfw hw_atl2_mcp_boot_complete
            hw_atl2_utils_soft_reset
        """),
    ],
    "rules": poll_rules(2, 0),
}

HW_ATL2_UTILS_FW_C = {
    "out": "hw_atl2_utils_fw.c",
    "sources": "hw_atl2/hw_atl2_utils_fw.c",
    "parts": [
        ("text", A2_C_INCLUDES),
        ("text", A2_LAYOUT),
        ("lines", "hw_atl2/hw_atl2_utils_fw.c", 16, 72),
        ("funcs", "hw_atl2/hw_atl2_utils_fw.c", """
            hw_atl2_shared_buffer_read_block hw_atl2_shared_buffer_finish_ack
            aq_a2_fw_init aq_a2_fw_deinit a2_link_speed_mask2fw
            a2_fw_lkp_to_mask aq_a2_fw_set_link_speed
            aq_a2_fw_set_mpi_flow_control aq_a2_fw_upd_eee_rate_bits
            aq_a2_fw_set_state aq_a2_fw_update_link_status
            aq_a2_fw_get_mac_permanent aq_a2_fill_a0_stats
            aq_a2_fill_b0_stats aq_a2_fw_update_stats aq_a2_fw_renegotiate
            hw_atl2_utils_get_fw_version hw_atl2_utils_get_filter_caps
            aq_a2_fw_set_downshift aq_a2_fw_set_wol_params
            aq_a2_fw_set_power aq_a2_fw_set_flow_control
            aq_a2_fw_get_flow_control
        """),
        ("lines", "hw_atl2/hw_atl2_utils_fw.c", 699, 718),
    ],
    "rules": poll_rules(2, 0) + [
        ("res", r"^#define hw_atl2_shared_buffer_read_safe\(HW, ITEM, DATA\) "
                r"\\\n\(\{\\\n.*?^\}\)$",
         r"#define hw_atl2_shared_buffer_read_safe(HW, ITEM, DATA) \\\n"
         r"\thw_atl2_shared_buffer_read_block((HW), \\\n"
         r"\t\t(u32)(offsetof(struct fw_interface_out, ITEM) / sizeof(u32) + \\\n"
         r"\t\t      AQ_BUILD_BUG_ON_ZERO((offsetof(struct fw_interface_out, ITEM) % \\\n"
         r"\t\t\t\t\t    sizeof(u32)) != 0)), \\\n"
         r"\t\t(u32)(sizeof(((struct fw_interface_out *)0)->ITEM) / sizeof(u32) + \\\n"
         r"\t\t      AQ_BUILD_BUG_ON_ZERO((sizeof(((struct fw_interface_out *)0)->ITEM) % \\\n"
         r"\t\t\t\t\t    sizeof(u32)) != 0)), \\\n"
         r"\t\t(DATA))", 1,
         "The Microsoft compiler has no statement that gives a value. The two "
         "build checks are now parts of the two numbers; see aq_compat.h."),
        ("re", r"^\t\.(get_mac_temp|get_phy_temp|set_eee_rate|"
               r"get_eee_rate|"
               r"set_phyloopback)\s*= aq_a2_fw_\w+,\n", "", 5,
         "These firmware operations come with later steps of the plan."),
        ("lit", "link_options.downshift_retry = counter;",
         "link_options.downshift_retry = (u8)counter;", 1,
         "Narrowing to the 4-bit field made explicit; Upstream has the same "
         "narrowing."),
    ],
}

HW_ATL2_C = {
    "out": "hw_atl2.c",
    "sources": "hw_atl2/hw_atl2.c",
    "parts": [
        ("text", A2_C_INCLUDES),
        ("lines", "hw_atl2/hw_atl2.c", 21, 31),
        ("lines", "hw_atl2/hw_atl2.c", 33, 98),
        ("funcs", "hw_atl2/hw_atl2.c", """
            hw_atl2_filter_tag_get hw_atl2_filter_tag_put
            hw_atl2_sem_act_rslvr_get hw_atl2_hw_reset hw_atl2_tc_ptp_set
            hw_atl2_hw_queue_to_tc_map_set hw_atl2_hw_qos_set
            hw_atl2_hw_rss_set hw_atl2_hw_init_tx_tc_rate_limit
            hw_atl2_hw_init_tx_path
            hw_atl2_hw_init_new_rx_filters
            hw_atl2_hw_new_rx_filter_vlan_promisc
            hw_atl2_hw_new_rx_filter_promisc hw_atl2_act_rslvr_table_set
            hw_atl2_hw_init_rx_path hw_atl2_hw_mac_addr_set hw_atl2_hw_init
            hw_atl2_hw_ring_rx_init hw_atl2_hw_ring_tx_init
        """),
        ("lines", "hw_atl2/hw_atl2.c", 757, 757),
        ("funcs", "hw_atl2/hw_atl2.c", """
            hw_atl2_hw_packet_filter_set hw_atl2_hw_multicast_list_set
            hw_atl2_hw_interrupt_moderation_set hw_atl2_hw_stop
            hw_atl2_utils_get_hw_stats hw_atl2_enable_ptp aq_get_ptp_ts
            hw_atl2_hw_ring_tx_ptp_get_ts hw_atl2_hw_rx_extract_ts
            hw_atl2_adj_clock_freq hw_atl2_hw_tx_ptp_ring_init
            hw_atl2_hw_rx_ptp_ring_init hw_atl2_hw_get_clk_sel
            hw_atl2_rxf_l3_is_equal hw_atl2_new_fl3l4_find_l3
            hw_atl2_rxf_l3_get hw_atl2_rxf_l3_put hw_atl2_rxf_l4_is_equal
            hw_atl2_new_fl3l4_find_l4 hw_atl2_rxf_l4_put hw_atl2_rxf_l4_get
            hw_atl2_new_fl3l4_configure hw_atl2_hw_fl3l4_set
            hw_atl2_hw_fl2_set hw_atl2_hw_fl2_clear
        """),
        ("lines", "hw_atl2/hw_atl2.c", 1605, 1664),
    ],
    "rules": poll_rules(1, 0) + [
        ("re", r"^\t\.(hw_filter_vlan_\w+|hw_get_regs|"
               r"hw_set_loopback|hw_adj_sys_clock|hw_gpio_pulse)"
               r"\s*= hw_atl\w+,\n", "", 6,
         "These chip operations are not in the Port (docs/PLAN.md, step 5)."),
        ("re", r"\bIFF_(PROMISC|ALLMULTI|MULTICAST|BROADCAST|UNICAST_FLT)\b",
         r"AQ_IFF_\1", 2,
         "The Windows header ws2ipdef.h gives IFF_BROADCAST and IFF_MULTICAST "
         "other values, so the Port has its own names for the Linux flags."),
        ("re", r"index = (priv->art_base_index \+ HW_ATL2_RPF_\w+_INDEX"
               r"(?: \+ i|\s+\+\s+(?:data->)?location)?);",
         r"index = (u8)(\1);", 9,
         "Narrowing to u8 made explicit; Upstream has the same narrowing."),
        ("re", r"(hw_atl2_rpf_l3_v6_(?:dest|src)_addr_set\(self,\n[\t ]+)idx,",
         r"\1(u8)idx,", 2,
         "Narrowing to u8 made explicit; Upstream has the same narrowing."),
        ("re", r"(l[34]_idx = )(hw_atl2_new_fl3l4_find_l[34]\(self, &l[34]\);)",
         r"\1(s8)\2", 2,
         "Narrowing to s8 made explicit; Upstream has the same narrowing. The "
         "value is a filter index or -ENOSPC."),
        ("lit", "HW_ATL2_RPF_TAG_PCP_MASK, action);",
         "(u32)HW_ATL2_RPF_TAG_PCP_MASK, action);", 1,
         "The mask is 7 << 29, a negative int. The Microsoft compiler reports "
         "its change to u32."),
        ("lit", "(i == priv->l2_filters_base_index) ?",
         "((u32)i == priv->l2_filters_base_index) ?", 1,
         "The Microsoft compiler reports a compare of signed with unsigned."),
        ("lit", "self->aq_nic_cfg->tx_itr = hw_atl2_timers_table_tx_ [speed_index][1] * 2;",
         "self->aq_nic_cfg->tx_itr = (u16)(hw_atl2_timers_table_tx_[speed_index][1] * 2);", 1,
         "Narrowing to u16 made explicit; the table values are below 0x200."),
        ("lit", "self->aq_nic_cfg->rx_itr = hw_atl2_timers_table_rx_ [speed_index][1] * 2;",
         "self->aq_nic_cfg->rx_itr = (u16)(hw_atl2_timers_table_rx_[speed_index][1] * 2);", 1,
         "Narrowing to u16 made explicit; the table values are below 0x200."),
    ],
}

HW_ATL2_LLH_H = {
    "out": "hw_atl2_llh.h",
    "sources": "hw_atl2/hw_atl2_llh.c",
    "auto": "hw_atl2/hw_atl2_llh.c",
    "before": [("text", """
#ifndef HW_ATL2_LLH_H
#define HW_ATL2_LLH_H

#include "aq_compat.h"

struct aq_hw_s;
""")],
    "after": [("text", "#endif /* HW_ATL2_LLH_H */")],
}

HW_ATL2_LLH_C = {
    "out": "hw_atl2_llh.c",
    "sources": "hw_atl2/hw_atl2_llh.c",
    "auto": "hw_atl2/hw_atl2_llh.c",
    "before": [("text", """
#include "aq_hw.h"
#include "hw_atl2_llh.h"
#include "hw_atl2_llh_internal.h"
""")],
    "rules": [
        ("re", r"^\treturn (aq_hw_write_reg\(aq_hw, "
               r"HW_ATL2_(?:MIF_BOOT_REG|MCP_HOST_REQ_INT_CLR)_ADR,)", r"\t\1", 2,
         "A function of the type void gives no value; the Microsoft compiler "
         "reports the return of one."),
    ],
}

FILES = [
    AQ_HW_H, HW_ATL_UTILS_H, HW_ATL_LLH_INTERNAL_H, HW_ATL_B0_INTERNAL_H,
    HW_ATL_B0_H, AQ_HW_UTILS_C, AQ_PCI_FUNC_C, HW_ATL_UTILS_C,
    HW_ATL_UTILS_FW2X_C, HW_ATL_B0_C, HW_ATL_LLH_H, HW_ATL_LLH_C,
    HW_ATL2_H, HW_ATL2_INTERNAL_H, HW_ATL2_LLH_INTERNAL_H, HW_ATL2_UTILS_H,
    HW_ATL2_UTILS_C, HW_ATL2_UTILS_FW_C, HW_ATL2_C, HW_ATL2_LLH_H,
    HW_ATL2_LLH_C,
]

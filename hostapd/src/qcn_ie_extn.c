/*
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "utils/includes.h"

#include "utils/common.h"
#include "common/ieee802_11_defs.h"
#include "ap/hostapd.h"
#include "ap/sta_info.h"
#include "cmn.h"
#include "wds_ie.h"
#include "qcn_ie_extn.h"
#include "240mhz.h"

/**
 * qcn_ie_begin - Start a new QCN Vendor IE.
 * @pos:     write pointer into the frame buffer
 * @len_ptr: output — pointer to the Len byte.
 *
 * Writes: EID(0xDD), Len(placeholder=0), OUI(8C:FD:F0), type(0x01),
 *         Version subelement(id=0x01, len=2, ver=1, subver=0).
 *
 * Returns the updated write pointer.
 */
u8 *qcn_ie_begin(u8 *pos, u8 **len_ptr)
{
	*pos++ = WLAN_EID_VENDOR_SPECIFIC;
	*len_ptr = pos;
	*pos++ = 0;
	WPA_PUT_BE24(pos, OUI_QCN);
	pos += 3;
	*pos++ = QCN_OUI_TYPE;
	*pos++ = QCN_ATTRIB_VERSION;
	*pos++ = 2;
	*pos++ = QCN_VER_ATTR_VER;
	*pos++ = QCN_VER_ATTR_SUBVERSION;
	return pos;
}

/**
 * qcn_ie_end - Finalise a QCN IE by back-filling the Len byte.
 * @len_ptr: pointer saved by qcn_ie_begin()
 * @end:     current write pointer (one past the last byte written)
 *
 * The Len field covers everything after itself: OUI(3)+type(1)+attrs.
 */
void qcn_ie_end(u8 *len_ptr, const u8 *end)
{
	*len_ptr = (u8)(end - len_ptr - 1);
}

static int wpa_parse_qcn_he_mcs_12_13_cap(struct ieee802_11_elems_extn *elems_extn,
					  const u8 *val, u8 tlen)
{
	if (tlen < QCN_HE_MCS_12_13_SUPP_ATTRIB_LEN) {
		wpa_printf(MSG_DEBUG,
			   "QCN IE: HE MCS 12/13 TLV too short (len=%u, need %u)",
			   tlen, QCN_HE_MCS_12_13_SUPP_ATTRIB_LEN);
		return -1;
	}

	elems_extn->he_mcs_12_13_peer_cap = ((u16)val[1] << 8) | val[0];
	return 0;
}

static void
ieee802_11_parse_qcn_vht_mcs_10_11_he_cap_ie(struct ieee802_11_elems_extn *elems_extn,
					     const u8 *pos, size_t elen)
{
	size_t off = 0;
	const u8 *p;
	size_t plen;

	if (!elems_extn || !pos)
		return;

	/* Caller guarantees OUI match; skip OUI(3) + type(1) */
	if (elen < 4 || pos[3] != QCN_OUI_TYPE)
		return;

	p    = pos + 4;
	plen = elen - 4;
	while (off + 2 <= plen) {
		u8 id  = p[off];
		size_t tln = p[off + 1];

		if (off + (size_t)2 + (size_t)tln > plen)
			break;
		if (id == QCN_ATTRIB_VHT_MCS10_11_SUPP &&
		    tln >= QCN_VHT_MCS10_11_SUPP_ATTRIB_LEN) {
			elems_extn->vht_mcs10_11_peer_cap = p[off + 2];
		} else if (id == QCN_ATTRIB_HE_2XLTF_160_80P80_SUPP &&
			   tln >= QCN_HE_2XLTF_160_80P80_SUPP_ATTRIB_LEN) {
			elems_extn->he_2xltf_160_80p80_peer_cap = p[off + 2];
		} else if (id == QCN_ATTRIB_CCK_SUPPORT &&
			   tln >= QCN_CCK_SUPPORT_ATTRIB_LEN) {
			elems_extn->cck_tx_5g_peer_cap =
				!!(p[off + 2] & BIT(QCN_CCK_TX_5G_ENABLED_POS));
		} else if (id == QCN_ATTRIB_BOARD_ID &&
			   tln >= QCN_BOARD_ID_ATTRIB_LEN) {
			elems_extn->board_id = WPA_GET_LE16(&p[off + 2]);
		} else if (id == QCN_ATTRIB_HE_400NS_SGI_SUPP &&
			   tln >= QCN_HE_400NS_SGI_SUPP_ATTRIB_LEN) {
			elems_extn->he_400ns_sgi_peer_cap =
				(p[off + 2] & 0x1) | ((p[off + 3] & 0x1) << 1);
		}
		off += (size_t)2 + (size_t)tln;
	}
}

static int ieee802_11_parse_qcn_he_mcs_12_13_ie(struct ieee802_11_elems_extn *elems_extn,
						const u8 *pos, size_t elen)
{
	size_t off = 0;
	int ret = -1;

	if (!elems_extn || !pos)
		return ret;

	/* Need at least OUI(3) + OUI-type(1)*/
	if (elen < 4 || pos[3] != QCN_OUI_TYPE)
		return ret;

	pos  += 4;
	elen -= 4;
	while (off + 2 <= elen) {
		u8 id   = pos[off];
		size_t tlen = pos[off + 1];

		if (off + (size_t)2 + (size_t)tlen > elen) {
			wpa_printf(MSG_DEBUG,
				   "QCN IE MCS 12/13: truncated TLV id=0x%02x len=%zu",
				   id, tlen);
			break;
		}

		if (id == QCN_ATTRIB_HE_MCS_12_13_SUPP) {
			ret = wpa_parse_qcn_he_mcs_12_13_cap(elems_extn, pos + off + 2, tlen);
			return ret;
		}

		off += (size_t)2 + (size_t)tlen;
	}

	return 0;
}

int ieee802_11_parse_vendor_specific_elems_extn(struct ieee802_11_elems *elems,
						unsigned int oui_flag,
						const u8 *pos, size_t elen)
{
	int ret = -1;
	switch (oui_flag) {
	case OUI_QCN:
		if (elen < 4 || pos[3] != QCN_OUI_TYPE)
			return -1;
		elems->elems_extn.qcn_node = true;
		ret = ieee802_11_parse_vendor_specific_eht_240mhz_cap_extn(
				elems, oui_flag, pos, elen);
		ret = ieee802_11_parse_qcn_he_mcs_12_13_ie(&elems->elems_extn, pos, elen);
		ieee802_11_parse_qcn_vht_mcs_10_11_he_cap_ie(&elems->elems_extn,
							     pos, elen);
		return ret;
	case OUI_WDS_IE:
		/*
		 * WDS vendor IE: OUI(3) + Type(1) + Cap(1) + Ver(1) = 6 bytes.
		 * pos[3] is the OUI type byte.
		 */
		if (elen >= WDS_IE_PAYLOAD_LEN &&
		    pos[3] == WDS_IE_OUI_TYPE) {
			elems->elems_extn.wds_ie     = pos;
			elems->elems_extn.wds_ie_len = (u8)elen;
			wpa_printf(MSG_DEBUG,
				   "WDS IE: parsed vendor IE from frame "
				   "(cap=0x%02x ver=%u)",
				   pos[4], pos[5]);
			return 0;
		}
		return -1;
	default:
		return ret;
	}
}

#ifdef QCN_IE
static size_t hostapd_qcn_buflen_add_he_mcs_12_13_attr(struct hostapd_data *hapd)
{
	if (!hapd->iconf->conf_extn.he_mcs_12_13_enabled ||
	    !hostapd_is_he_enabled(hapd))
		return 0;

	return QCN_ATTRIB_HDR_LEN + QCN_HE_MCS_12_13_SUPP_ATTRIB_LEN;
}

static size_t hostapd_qcn_buflen_add_vht_mcs10_11_attr(struct hostapd_data *hapd)
{
	if (!hapd->conf->bss_extn.vht_mcs_10_11_supp ||
	    !hostapd_is_vht_enabled(hapd))
		return 0;

	return QCN_ATTRIB_HDR_LEN + QCN_VHT_MCS10_11_SUPP_ATTRIB_LEN;
}

static size_t hostapd_qcn_buflen_add_he_400ns_sgi_attr(struct hostapd_data *hapd)
{
	if (!hapd->conf->bss_extn.he_400ns_sgi_supp ||
	    !hostapd_is_he_enabled(hapd))
		return 0;

	return QCN_ATTRIB_HDR_LEN + QCN_HE_400NS_SGI_SUPP_ATTRIB_LEN;
}

static size_t hostapd_qcn_buflen_add_he_2xltf_160_attr(struct hostapd_data *hapd)
{
	if (!hapd->conf->bss_extn.he_2xltf_160_80p80_supp ||
	    !hostapd_is_he_enabled(hapd))
		return 0;

	return QCN_ATTRIB_HDR_LEN + QCN_HE_2XLTF_160_80P80_SUPP_ATTRIB_LEN;
}

static size_t hostapd_qcn_buflen_add_cck_rx_5g_attr(struct hostapd_data *hapd)
{
	if (!hapd->conf->bss_extn.cck_rx_5g_supp)
		return 0;

	return QCN_ATTRIB_HDR_LEN + QCN_CCK_SUPPORT_ATTRIB_LEN;
}

size_t hostapd_modify_buflen_for_qcn_ie_extn(struct hostapd_data *hapd)
{
	size_t attr_len = 0;

	attr_len += hostapd_qcn_buflen_add_240mhz_attr(hapd);
	attr_len += hostapd_qcn_buflen_add_5ghz_320mhz_csa_attr(hapd);
	attr_len += hostapd_qcn_buflen_add_he_mcs_12_13_attr(hapd);
	attr_len += hostapd_qcn_buflen_add_vht_mcs10_11_attr(hapd);
	attr_len += hostapd_qcn_buflen_add_he_400ns_sgi_attr(hapd);
	attr_len += hostapd_qcn_buflen_add_he_2xltf_160_attr(hapd);
	attr_len += hostapd_qcn_buflen_add_cck_rx_5g_attr(hapd);
	if (attr_len)
		attr_len += QCN_IE_HDR_LEN;

	return attr_len;
}


u8 * qcn_eid_add_he_mcs_12_13_attr(u16 self_cap, bool is_enabled, u8 *pos)
{
	u8 l80_nss, g80_nss;

	if (!is_enabled)
		return pos;

	l80_nss = QCN_HE_MCS_12_13_EXTRACT_NSS(self_cap, QCN_HE_MCS_12_13_L80_SHIFT);
	g80_nss = QCN_HE_MCS_12_13_EXTRACT_NSS(self_cap, QCN_HE_MCS_12_13_G80_SHIFT);

	*pos++ = QCN_ATTRIB_HE_MCS_12_13_SUPP;
	*pos++ = QCN_HE_MCS_12_13_SUPP_ATTRIB_LEN;
	*pos++ = l80_nss; /* byte[0]: L80 NSS bitmap (≤80 MHz) */
	*pos++ = g80_nss; /* byte[1]: G80 NSS bitmap (>80 MHz) */
	return pos;
}

/**
 * qcn_eid_add_vht_mcs10_11_attr - Encode VHT MCS 10/11 support attribute
 * @is_enabled: true when VHT MCS10/11 is configured for this BSS
 * @pos: write cursor
 *
 * Appends: id(0x02) + len(1) + value(1=supported).
 * Returns the updated write cursor.
 */
u8 *qcn_eid_add_vht_mcs10_11_attr(bool is_enabled, u8 *pos)
{
	if (!is_enabled)
		return pos;

	*pos++ = QCN_ATTRIB_VHT_MCS10_11_SUPP;
	*pos++ = QCN_VHT_MCS10_11_SUPP_ATTRIB_LEN;
	*pos++ = 1; /* supported */
	return pos;
}

/**
 * qcn_eid_add_he_400ns_sgi_attr - Encode HE 400ns SGI support attribute
 * @is_enabled: true when HE 400ns SGI is configured for this BSS
 * @pos: write cursor
 *
 * Appends: id(0x03) + len(3) + byte[0](1xLTF) + byte[1](2xLTF) + byte[2](0)
 */
u8 *qcn_eid_add_he_400ns_sgi_attr(bool is_enabled, u8 *pos)
{
	if (!is_enabled)
		return pos;

	*pos++ = QCN_ATTRIB_HE_400NS_SGI_SUPP;
	*pos++ = QCN_HE_400NS_SGI_SUPP_ATTRIB_LEN;
	*pos++ = 1; /* 1xLTF + 0.4us GI supported */
	*pos++ = 1; /* 2xLTF + 0.4us GI supported */
	*pos++ = 0; /* 4xLTF + 0.4us GI: not yet supported */
	return pos;
}

/**
 * qcn_eid_add_he_2xltf_160_attr - Encode HE 2xLTF 160/80+80 MHz attribute
 * @is_enabled: true when HE 2xLTF 160 is configured for this BSS
 * @pos: write cursor
 *
 * Appends: id(0x04) + len(1) + value(1=supported)
 */
u8 *qcn_eid_add_he_2xltf_160_attr(bool is_enabled, u8 *pos)
{
	if (!is_enabled)
		return pos;

	*pos++ = QCN_ATTRIB_HE_2XLTF_160_80P80_SUPP;
	*pos++ = QCN_HE_2XLTF_160_80P80_SUPP_ATTRIB_LEN;
	*pos++ = 1; /* supported */
	return pos;
}

/**
 * qcn_eid_add_board_id_attr - Encode board_id attribute in QCN IE.
 * @board_id: self PCI device ID (2-byte LE); 0 = unknown, do not advertise
 * @pos: write cursor
 *
 * Appends: id(0x10) + len(2) + device_id_le16
 */
u8 *qcn_eid_add_board_id_attr(u16 board_id, u8 *pos)
{
	if (!board_id)
		return pos;

	*pos++ = QCN_ATTRIB_BOARD_ID;
	*pos++ = QCN_BOARD_ID_ATTRIB_LEN;
	WPA_PUT_LE16(pos, board_id);
	pos += 2;
	return pos;
}

/**
 * hostapd_mlo_partner_has_cck_rx_5g - Check if any MLO partner 5 GHz link
 *                                     has cck_rx_5g_supp enabled.
 * @hapd: current BSS
 *
 * Used in the AssocResp path: when the current radio does not have
 * cck_rx_5g_supp but a 5 GHz MLO partner link does, we still advertise
 * CCK RX support so the STA knows the MLD can receive CCK on 5 GHz.
 */
static bool hostapd_mlo_partner_has_cck_rx_5g(struct hostapd_data *hapd)
{
#ifdef CONFIG_IEEE80211BE
	struct hostapd_data *partner;

	if (!hapd->conf->mld_ap || !hapd->mld)
		return false;

	for_each_mld_link(partner, hapd) {
		if (partner == hapd)
			continue;
		if (!partner->iface || !partner->conf)
			continue;
		if (is_5ghz_freq(partner->iface->freq) &&
		    partner->conf->bss_extn.cck_rx_5g_supp)
			return true;
	}
#endif /* CONFIG_IEEE80211BE */
	return false;
}

/**
 * qcn_eid_add_cck_rx_5g_attr - Encode CCK RX 5 GHz support attribute.
 * @hapd: current BSS (used for MLO partner check in AssocResp path)
 * @sta:  associating station, or NULL for Beacon/ProbeResp
 * @pos:  write cursor
 *
 * Beacon / Probe Response (sta == NULL):
 *   Advertise if cck_rx_5g_supp is set on this BSS.
 *
 * Association Response (sta != NULL):
 *   Advertise if:
 *     - the STA indicated CCK TX support (cck_tx_5g_peer_cap), AND
 *     - either this BSS has cck_rx_5g_supp, OR an MLO partner 5 GHz
 *       link has cck_rx_5g_supp (MLO partner link path).
 *
 * Appends: id(0x0F) + len(1) + value(bit0=RX capable)
 */
u8 *qcn_eid_add_cck_rx_5g_attr(struct hostapd_data *hapd,
				struct sta_info *sta, u8 *pos)
{
	bool advertise = false;

	if (!hapd || !hapd->conf)
		return pos;

	if (!sta) {
		/* Beacon / Probe Response: advertise own capability */
		advertise = hapd->conf->bss_extn.cck_rx_5g_supp;
	} else {
		/* Association Response: only if STA supports CCK TX on 5 GHz */
		if (!sta->sta_extn.cck_tx_5g_peer_cap)
			return pos;
		if (hapd->conf->bss_extn.cck_rx_5g_supp) {
			advertise = true;
		} else {
			/* MLO partner link path */
			advertise = hostapd_mlo_partner_has_cck_rx_5g(hapd);
		}
	}

	if (!advertise)
		return pos;

	*pos++ = QCN_ATTRIB_CCK_SUPPORT;
	*pos++ = QCN_CCK_SUPPORT_ATTRIB_LEN;
	*pos++ = BIT(QCN_CCK_RX_5G_ENABLED_POS);
	return pos;
}

u8 * hostapd_eid_qcn_vendor_ie_extn(struct hostapd_data *hapd, u8 *eid,
				    enum ieee80211_op_mode opmode)
{
	u8 *pos = eid;
	u8 *len_ptr = NULL;

	if (!eid)
		return eid;

	if (!hapd || !hapd->iface || !hapd->iconf)
		return eid;

	pos = qcn_ie_begin(pos, &len_ptr);
	pos = hostapd_qcn_eid_add_240mhz_attr(hapd, pos, opmode);
	pos = hostapd_qcn_eid_add_5ghz_320mhz_csa_attr(hapd, pos);
	pos = qcn_eid_add_he_mcs_12_13_attr(hapd->iface->iface_extn.he_mcs_12_13_radio_cap,
					   hapd->iconf->conf_extn.he_mcs_12_13_enabled &&
					   hostapd_is_he_enabled(hapd),
					   pos);
	pos = qcn_eid_add_vht_mcs10_11_attr(hapd->conf->bss_extn.vht_mcs_10_11_supp &&
					    hostapd_is_vht_enabled(hapd), pos);
	pos = qcn_eid_add_he_400ns_sgi_attr(hapd->conf->bss_extn.he_400ns_sgi_supp &&
					    hostapd_is_he_enabled(hapd), pos);
	pos = qcn_eid_add_he_2xltf_160_attr(hapd->conf->bss_extn.he_2xltf_160_80p80_supp &&
					    hostapd_is_he_enabled(hapd), pos);
	pos = qcn_eid_add_cck_rx_5g_attr(hapd, NULL, pos);
	pos = qcn_eid_add_board_id_attr(hapd->iface->iface_extn.board_id, pos);

	if (pos == eid + QCN_IE_HDR_LEN)
		return eid;

	qcn_ie_end(len_ptr, pos);
	return pos;
}


/**
 * hostapd_eid_qcn_vendor_ie_assocresp_extn - Build QCN IE for AssocResp.
 * @hapd:   current BSS
 * @eid:    write cursor
 * @opmode: operating mode
 * @sta:    associating station (must not be NULL)
 *
 * Identical to hostapd_eid_qcn_vendor_ie_extn() except that the CCK
 * attribute is gated on the STA's CCK TX capability and the MLO partner
 * link path is evaluated.
 */
u8 * hostapd_eid_qcn_vendor_ie_assocresp_extn(struct hostapd_data *hapd,
					      u8 *eid,
					      enum ieee80211_op_mode opmode,
					      struct sta_info *sta)
{
	u8 *pos = eid;
	u8 *len_ptr = NULL;

	if (!eid || !hapd || !hapd->iface || !hapd->iconf)
		return eid;

	pos = qcn_ie_begin(pos, &len_ptr);
	pos = hostapd_qcn_eid_add_240mhz_attr(hapd, pos, opmode);
	pos = hostapd_qcn_eid_add_5ghz_320mhz_csa_attr(hapd, pos);
	pos = qcn_eid_add_he_mcs_12_13_attr(hapd->iface->iface_extn.he_mcs_12_13_radio_cap,
					   hapd->iconf->conf_extn.he_mcs_12_13_enabled &&
					   hostapd_is_he_enabled(hapd),
					   pos);
	pos = qcn_eid_add_vht_mcs10_11_attr(hapd->conf->bss_extn.vht_mcs_10_11_supp &&
					    hostapd_is_vht_enabled(hapd), pos);
	pos = qcn_eid_add_he_400ns_sgi_attr(hapd->conf->bss_extn.he_400ns_sgi_supp &&
					    hostapd_is_he_enabled(hapd), pos);
	pos = qcn_eid_add_he_2xltf_160_attr(hapd->conf->bss_extn.he_2xltf_160_80p80_supp &&
					    hostapd_is_he_enabled(hapd), pos);
	pos = qcn_eid_add_cck_rx_5g_attr(hapd, sta, pos);
	pos = qcn_eid_add_board_id_attr(hapd->iface->iface_extn.board_id, pos);

	if (pos == eid + QCN_IE_HDR_LEN)
		return eid;

	qcn_ie_end(len_ptr, pos);
	return pos;
}
#endif /* QCN_IE */

void hostapd_drv_set_peer_he_mcs_12_13_cap_extn(struct hostapd_data *hapd,
						struct ieee802_11_elems_extn *elems_extn)
{
	struct hostapd_iface_extn *iface_extn = &hapd->iface->iface_extn;
	if (!elems_extn || !hapd->iconf->conf_extn.he_mcs_12_13_enabled)
		return;

	iface_extn->he_mcs_12_13_peer_cap = elems_extn->he_mcs_12_13_peer_cap;
	hostapd_set_he_mcs_12_13_peer_cap_extn(hapd);
	return;
}

/* VHT MCS 10/11 peer capability is parsed from the QCN IE by
 * ieee802_11_parse_vendor_specific_elems_extn() and stored in
 * elems->elems_extn.vht_mcs10_11_peer_cap.  Use it here.
 */
void hostapd_drv_set_vht_mcs_10_11_supp_extn(struct hostapd_data *hapd,
					     struct sta_info *sta,
					     struct ieee802_11_elems_extn *elems_extn)
{
	if (!sta || !elems_extn)
		return;

	sta->sta_extn.qcn_node = elems_extn->qcn_node;

	if (!sta->vht_capabilities)
		return;

	if (hapd->conf->bss_extn.vht_mcs_10_11_supp &&
	    elems_extn->vht_mcs10_11_peer_cap)
		sta->sta_extn.higher_vhtmcs_supp = 0xff;
	else if (hapd->conf->bss_extn.vht_mcs_10_11_nq2q_peer_supp)
		sta->sta_extn.higher_vhtmcs_supp = 0xff;
	else
		sta->sta_extn.higher_vhtmcs_supp = 0;

	hostapd_logger(hapd, sta->addr, HOSTAPD_MODULE_IEEE80211,
		       HOSTAPD_LEVEL_DEBUG,
		       "VHT MCS10/11: peer_cap=%d nq2q=%d higher_vhtmcs_supp=0x%02x",
		       elems_extn->vht_mcs10_11_peer_cap,
		       hapd->conf->bss_extn.vht_mcs_10_11_nq2q_peer_supp,
		       sta->sta_extn.higher_vhtmcs_supp);
}

void hostapd_set_qcn_node_extn(struct sta_info *sta,
				       struct ieee802_11_elems_extn *elems_extn)
{
	if (!sta || !elems_extn)
		return;

	sta->sta_extn.qcn_node = elems_extn->qcn_node;
	sta->sta_extn.board_id = elems_extn->board_id;
}

/* HE 400ns SGI and 2xLTF 160/80+80 MHz: copy_sta_he_capab() has
 * now set WLAN_STA_HE. Compute he_cap_info_internal bitmap.
 */
void hostapd_drv_set_he_400ns_sig_2xltf_160_supp_extn(struct hostapd_data *hapd,
						      struct sta_info *sta,
						      struct ieee802_11_elems_extn
						      *elems_extn)
{
	u32 he_cap_internal = 0;

	if (!elems_extn)
		return;

	if (hapd->conf->bss_extn.he_400ns_sgi_supp)
		he_cap_internal |= elems_extn->he_400ns_sgi_peer_cap & 0x3;
	if (hapd->conf->bss_extn.he_2xltf_160_80p80_supp &&
	    elems_extn->he_2xltf_160_80p80_peer_cap)
		he_cap_internal |= BIT(2);

	sta->sta_extn.he_cap_info_internal = he_cap_internal;

	hostapd_logger(hapd, sta->addr, HOSTAPD_MODULE_IEEE80211,
		       HOSTAPD_LEVEL_DEBUG,
		       "HE cap internal: 400ns_sgi=0x%02x 2xltf_160=%u he_cap_internal=0x%08x",
		       elems_extn->he_400ns_sgi_peer_cap,
		       elems_extn->he_2xltf_160_80p80_peer_cap,
		       he_cap_internal);
}

/**
 * hostapd_set_sta_vht_mcs10_11_and_he_cap_internal_extn - Set to driver of peer
 * VHT MCS10/11 and HE cap internal
 * @hapd: hostapd BSS data
 * @sta_addr: MAC address of the associated peer
 * @supp: 1 if peer supports VHT MCS10/11, 0 otherwise
 *
 * Sends a QCA vendor command (SET_WIFI_CONFIGURATION with attr 154) to inform
 * the driver of the negotiated VHT MCS10/11 capability for the peer and
 * HE 400ns SIG with 160 MHz 2x LTF cap internal, so the driver can encode it
 * in the WMI peer assoc command.
 */
void hostapd_set_sta_vht_mcs10_11_and_he_cap_internal_extn(struct hostapd_data *hapd,
							   struct sta_info *sta)
{
	u8 supp;
	u32 he_cap_internal;

	if (!sta)
		return;

	/* hostapd parsed the Multi-AP bit into WLAN_STA_MULTI_AP. */
	sta->sta_extn.multi_ap_mesh_node =
		!!(sta->flags & WLAN_STA_MULTI_AP);
	sta->sta_extn.multi_ap_mesh_node_valid = true;

	supp = sta->sta_extn.higher_vhtmcs_supp ? 1 : 0;
	he_cap_internal = sta->sta_extn.he_cap_info_internal;

	wpa_printf(MSG_DEBUG,
			   "QCN: sending vendor cmd for " MACSTR
			   " node=%u VHT MCS10/11 supp=%d he_cap_internal=0x%08x",
			   MAC2STR(sta->addr), sta->sta_extn.qcn_node,
			   supp, he_cap_internal);

#ifdef RDK_ONEWIFI
	if (hapd->driver &&
	    hapd->driver->set_sta_vht_mcs10_11_and_he_cap_internal)
		hapd->driver->set_sta_vht_mcs10_11_and_he_cap_internal(
			hapd->drv_priv, sta->addr, supp, he_cap_internal);
#else /* RDK_ONEWIFI */
	nl80211_set_vht_mcs10_11_and_he_cap_internal_extn(hapd->drv_priv,
								  sta->addr,
								  supp,
								  he_cap_internal,
								  sta->sta_extn.qcn_node,
								  sta->sta_extn.board_id);
#endif /* RDK_ONEWIFI */
}

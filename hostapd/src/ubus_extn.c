// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
* Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
*/

#include "utils/includes.h"
#include <math.h>

#include "utils/common.h"
#include "utils/list.h"
#include "common/ieee802_11_defs.h"
#include "common/hw_features_common.h"
#include "common/wpa_ctrl.h"
#include "drivers/driver.h"
#include "ap/hostapd.h"
#include "ap/beacon.h"
#include "ap/ap_config.h"
#include "ap/ap_drv_ops.h"
#include "ap/hw_features.h"
#include "ap/acs.h"
#include "ap/sta_info.h"
#include "ap/ubus.h"
#include <libubus.h>
#include <libubox/blobmsg.h>
#include "ubus_extn.h"
#include "cmn.h"

enum {
	STATUS_STA_STATE,
	__STATUS_MAX,
};

static const struct blobmsg_policy status_policy[__STATUS_MAX] = {
	[STATUS_STA_STATE] = { .name = "state", .type = BLOBMSG_TYPE_STRING },
};

static void phy_status_cb(struct ubus_request *req, int type, struct blob_attr *msg)
{
	struct blob_attr *tb[__STATUS_MAX];
	int *result = (int *)req->priv;

	if (!msg) {
		*result = false;
		return;
	}

	blobmsg_parse(status_policy, __STATUS_MAX, tb, blob_data(msg), blob_len(msg));

	if (tb[STATUS_STA_STATE]) {
		char *state = blobmsg_get_string(tb[STATUS_STA_STATE]);

		if (!state || !strlen(state)) {
			*result = 0;
			return;
		}

		wpa_printf(MSG_INFO, "state of station is %s", state);

		if (!strcmp(state, "COMPLETED"))
			*result = 1;
		else
			*result = 0;
	}
}

bool hostapd_ubus_is_bhsta_configured(struct hostapd_iface *iface)
{
	u32 id;
	struct ubus_context *ctx = NULL;
	struct blob_buf *b = NULL;
	int ret = -1;
	int status = 0;
	int hw_idx = 0;
	struct hostapd_data *hapd = iface->bss[0];
	const char *phy = hostapd_drv_get_radio_name(hapd);

	if (!phy)
		return false;

	ctx = ubus_ap_fetch_context_extn();
	if (!ctx)
		return false;

	if (iface->current_hw_info)
		hw_idx = iface->current_hw_info->hw_idx;

	ret = ubus_lookup_id(ctx, "wpa_supplicant", &id);
	if (ret) {
		wpa_printf(MSG_INFO, "ubus look up failed %d", ret);
		return false;
	}

	b = ubus_ap_fetch_bbuf_extn();
	if (!b)
		return false;

	blob_buf_init(b, 0);
	blobmsg_add_string(b, "phy", phy);
	blobmsg_add_u32(b, "radio", hw_idx);

	ret = ubus_invoke(ctx, id, "phy_status", b->head, phy_status_cb, &status, 3000);
	if (ret) {
		wpa_printf(MSG_DEBUG, "station not configured %d", ret);
		return false;
	}

	wpa_printf(MSG_INFO, "received status is %d", status);
	return status ? true : false;
}

enum {
	MESH_STATE_HANDLED,
	__MESH_STATE_MAX
};

static const struct blobmsg_policy mesh_state_policy[__MESH_STATE_MAX] = {
	[MESH_STATE_HANDLED] = { "handled", BLOBMSG_TYPE_BOOL },
};

struct hostapd_ubus_mesh_state_result {
	bool handled;
};

static int hostapd_ubus_mesh_radio_idx(struct hostapd_iface *iface)
{
	if (!iface || !iface->conf)
		return -1;

	if (iface->current_hw_info)
		return iface->current_hw_info->hw_idx;

	return iface->conf->radio_idx;
}

static void hostapd_ubus_mesh_state_cb(struct ubus_request *req, int type,
				       struct blob_attr *msg)
{
	struct hostapd_ubus_mesh_state_result *result = req->priv;
	struct blob_attr *tb[__MESH_STATE_MAX];

	if (!result)
		return;

	result->handled = false;
	if (!msg)
		return;

	blobmsg_parse(mesh_state_policy, __MESH_STATE_MAX, tb,
		      blob_data(msg), blob_len(msg));

	if (tb[MESH_STATE_HANDLED])
		result->handled = blobmsg_get_bool(tb[MESH_STATE_HANDLED]);
}

int hostapd_ubus_mesh_set_state(struct hostapd_iface *iface, bool stop)
{
	struct hostapd_data *hapd;
	struct hostapd_ubus_mesh_state_result result = { 0 };
	struct hostapd_channel_info info;
	struct hostapd_freq_params freq_params;
	struct hostapd_hw_modes *mode;
	struct hostapd_config *iconf;
	struct ubus_context *ctx;
	struct blob_buf *b;
	const char *phy;
	uint32_t id;
	const char *method;
	int radio;
	int ret;
	u8 channel;

	if (!iface || !iface->bss || iface->num_bss == 0)
		return 0;

	ctx = ubus_ap_fetch_context_extn();
	b = ubus_ap_fetch_bbuf_extn();
	if (!ctx || !b)
		return 0;

	hapd = iface->bss[0];
	iconf = hapd->iconf;
	mode = iface->current_mode;
	phy = hostapd_drv_get_radio_name(hapd);
	if (!phy || !phy[0]) {
		wpa_printf(MSG_INFO,
			   "%s: unable to determine radio name for %s",
			   __func__, hapd->conf->iface);
		return -1;
	}

	ret = ubus_lookup_id(ctx, "wpa_supplicant", &id);
	if (ret == UBUS_STATUS_NOT_FOUND) {
		wpa_printf(MSG_DEBUG,
			   "%s: wpa_supplicant not found, no companion mesh on %s",
			   __func__, phy);
		return 0;
	}
	if (ret) {
		wpa_printf(MSG_INFO,
			   "%s: failed to find wpa_supplicant ubus object for %s (ret=%d)",
			   __func__, phy, ret);
		return -1;
	}

	blob_buf_init(b, 0);
	blobmsg_add_string(b, "phy", phy);
	radio = hostapd_ubus_mesh_radio_idx(iface);
	if (radio >= 0)
		blobmsg_add_u32(b, "radio", radio);
	if (stop && iface->freq > 0)
		blobmsg_add_u32(b, "source_frequency", iface->freq);

	if (!stop) {
		if (iface->freq <= 0 ||
		    ieee80211_freq_to_chan(iface->freq, &channel) ==
		    NUM_HOSTAPD_MODES) {
			wpa_printf(MSG_INFO,
				   "%s: invalid AP recovery frequency %d for %s",
				   __func__, iface->freq, phy);
			return -1;
		}

		os_memset(&freq_params, 0, sizeof(freq_params));
		os_memset(&info, 0, sizeof(info));
		info.mode = iconf->hw_mode;
		info.freq = iface->freq;
		info.channel = channel;
		info.edmg.enabled = iconf->enable_edmg;
		info.edmg.channel = iconf->edmg_channel;
		info.ht.enabled = iconf->ieee80211n;
		info.vht.enabled = iconf->ieee80211ac;
		info.he.enabled = iconf->ieee80211ax;
		info.eht.enabled = iconf->ieee80211be;
		info.uhr.enabled = iconf->ieee80211bn;
		info.ht.sec_channel_offset = iconf->secondary_channel;
		info.oper_chwidth = hostapd_get_oper_chwidth(iconf);
		info.center_segment0 =
			hostapd_get_oper_centr_freq_seg0_idx(iconf);
		info.center_segment1 =
			hostapd_get_oper_centr_freq_seg1_idx(iconf);
		info.vht.caps = iconf->vht_capab;
		info.he.cap = mode ? &mode->he_capab[IEEE80211_MODE_AP] : NULL;
		info.eht.cap = mode ? &mode->eht_capab[IEEE80211_MODE_AP] : NULL;
		info.uhr.cap = mode ? &mode->uhr_capab[IEEE80211_MODE_AP] : NULL;
		info.eht.punct_bitmap = hostapd_get_punct_bitmap(hapd);
#ifdef CONFIG_IEEE80211BN
		info.uhr.npca_freq = hostapd_hw_get_freq(
			hapd, iconf->npca_primary_channel);
		info.uhr.npca_punct_bitmap = iconf->npca_punct_bitmap;
#endif /* CONFIG_IEEE80211BN */
		info.bandwidth_device = iconf->bandwidth_device;
		info.center_freq_device = iconf->center_freq_device;
		if (hostapd_set_freq_params(&freq_params, &info)) {
			wpa_printf(MSG_INFO,
				   "%s: failed to derive AP recovery chandef for %s",
				   __func__, phy);
			return -1;
		}

		blobmsg_add_u32(b, "frequency", freq_params.freq);
		blobmsg_add_u32(b, "bandwidth", freq_params.bandwidth);
		blobmsg_add_u32(b, "sec_chan_offset",
				freq_params.sec_channel_offset);
		if (freq_params.center_freq1)
			blobmsg_add_u32(b, "center_freq1",
					freq_params.center_freq1);
		if (freq_params.center_freq2)
			blobmsg_add_u32(b, "center_freq2",
					freq_params.center_freq2);
		if (freq_params.punct_bitmap)
			blobmsg_add_u32(b, "punct_bitmap",
					freq_params.punct_bitmap);
	}

	method = stop ? "mesh_stop_iface" : "mesh_start_iface";
	ret = ubus_invoke(ctx, id, method, b->head,
			  hostapd_ubus_mesh_state_cb, &result, 500);
	if (ret == UBUS_STATUS_NOT_FOUND) {
		wpa_printf(MSG_DEBUG,
			   "%s: %s method not found for %s",
			   __func__, method, phy);
		return 0;
	}
	if (ret) {
		wpa_printf(MSG_INFO,
			   "%s: %s failed for %s (ret=%d)",
			   __func__, method, phy, ret);
		return -1;
	}

	if (!result.handled) {
		wpa_printf(MSG_DEBUG,
			   "%s: %s not handled for %s",
			   __func__, method, phy);
		return 0;
	}

	return 1;
}

void hostapd_ubus_mesh_reenable_if_pending(struct hostapd_iface *iface)
{
	int ret;

	if (!iface || !iface->iface_extn.dfs_mesh_recovery_pending)
		return;

#ifdef CONFIG_MESH
	if (iface->mconf)
		return;
#endif /* CONFIG_MESH */

	ret = hostapd_ubus_mesh_set_state(iface, false);
	if (ret <= 0)
		return;

	iface->iface_extn.dfs_mesh_recovery_pending = false;
	wpa_printf(MSG_INFO,
		   "%s: restarted companion mesh VAP after AP recovery on %s",
		   __func__, iface->phy);
}

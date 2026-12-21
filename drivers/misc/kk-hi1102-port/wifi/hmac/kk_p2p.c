// SPDX-License-Identifier: GPL-2.0
/*
 * Kara Kutu G134 (MS-MICE E1a): CONFIG_KK_HI1102_M3C_P2P minimal HMAC P2P-DEV + ROC helpers.
 * Keeps -U_PRE_WLAN_FEATURE_P2P intact so existing STA paths and struct layouts remain unchanged.
 */
#include "oal_util.h"
#include "hmac_ext_if.h"
#include "hmac_resource.h"
#include "hmac_device.h"
#include "hmac_vap.h"
#include "hmac_fsm.h"
#include "hmac_config.h"
#include "hmac_p2p.h"

#undef  THIS_FILE_ID
#define THIS_FILE_ID OAM_FILE_ID_HMAC_P2P_C

typedef struct {
    oal_uint8 uc_priority;
} kk_p2p_prio_stru;

static const kk_p2p_prio_stru g_kk_vap_state_prio[MAC_VAP_STATE_BUTT] = {
    [MAC_VAP_STATE_UP]                = { 2 },
    [MAC_VAP_STATE_STA_WAIT_SCAN]     = { 10 },
    [MAC_VAP_STATE_STA_JOIN_COMP]     = { 10 },
    [MAC_VAP_STATE_STA_WAIT_AUTH_SEQ2]= { 10 },
    [MAC_VAP_STATE_STA_WAIT_AUTH_SEQ4]= { 10 },
    [MAC_VAP_STATE_STA_AUTH_COMP]     = { 10 },
    [MAC_VAP_STATE_STA_WAIT_ASOC]     = { 10 },
    [MAC_VAP_STATE_STA_OBSS_SCAN]     = { 10 },
    [MAC_VAP_STATE_STA_BG_SCAN]       = { 10 },
};

static const kk_p2p_prio_stru g_kk_fsm_input_prio[HMAC_FSM_INPUT_TYPE_BUTT] = {
    [HMAC_FSM_INPUT_RX_MGMT]          = { 0 },
    [HMAC_FSM_INPUT_RX_DATA]          = { 0 },
    [HMAC_FSM_INPUT_TX_DATA]          = { 0 },
    [HMAC_FSM_INPUT_TIMER0_OUT]       = { 0 },
    [HMAC_FSM_INPUT_MISC]             = { 0 },
    [HMAC_FSM_INPUT_START_REQ]        = { 0 },
    [HMAC_FSM_INPUT_SCAN_REQ]         = { 5 },
    [HMAC_FSM_INPUT_JOIN_REQ]         = { 5 },
    [HMAC_FSM_INPUT_AUTH_REQ]         = { 5 },
    [HMAC_FSM_INPUT_ASOC_REQ]         = { 5 },
    [HMAC_FSM_INPUT_LISTEN_REQ]       = { 5 },
    [HMAC_FSM_INPUT_LISTEN_TIMEOUT]   = { 0 },
};

oal_uint32 hmac_p2p_check_can_enter_state(mac_vap_stru *pst_mac_vap,
                                          hmac_fsm_input_type_enum_uint8 en_input_req)
{
    mac_device_stru *pst_mac_device;
    mac_vap_stru    *pst_other_vap;
    oal_uint8        uc_vap_idx;

    if (OAL_PTR_NULL == pst_mac_vap || en_input_req >= HMAC_FSM_INPUT_TYPE_BUTT)
        return OAL_ERR_CODE_PTR_NULL;

    pst_mac_device = mac_res_get_dev(pst_mac_vap->uc_device_id);
    if (OAL_PTR_NULL == pst_mac_device)
        return OAL_ERR_CODE_PTR_NULL;

    for (uc_vap_idx = 0; uc_vap_idx < pst_mac_device->uc_vap_num; uc_vap_idx++) {
        pst_other_vap = mac_res_get_mac_vap(pst_mac_device->auc_vap_id[uc_vap_idx]);
        if (OAL_PTR_NULL == pst_other_vap || pst_other_vap->uc_vap_id == pst_mac_vap->uc_vap_id)
            continue;
        if (pst_other_vap->en_vap_state < MAC_VAP_STATE_BUTT &&
            g_kk_vap_state_prio[pst_other_vap->en_vap_state].uc_priority >
            g_kk_fsm_input_prio[en_input_req].uc_priority)
            return OAL_ERR_CODE_CONFIG_BUSY;
    }
    return OAL_SUCC;
}

oal_uint32 hmac_check_p2p_vap_num(mac_device_stru *pst_mac_device, wlan_p2p_mode_enum_uint8 en_p2p_mode)
{
    if (OAL_PTR_NULL == pst_mac_device)
        return OAL_ERR_CODE_PTR_NULL;

    if (WLAN_P2P_DEV_MODE != en_p2p_mode)
        return OAL_ERR_CODE_INVALID_CONFIG;

    if (pst_mac_device->st_p2p_info.uc_p2p_device_num >= 1)
        return OAL_ERR_CODE_CONFIG_EXCEED_SPEC;

    if (pst_mac_device->uc_sta_num >= WLAN_SERVICE_STA_MAX_NUM_PER_DEVICE)
        return OAL_ERR_CODE_CONFIG_EXCEED_SPEC;

    return OAL_SUCC;
}

oal_uint32 hmac_p2p_send_listen_expired_to_host(hmac_vap_stru *pst_hmac_vap)
{
    mac_device_stru              *pst_mac_device;
    frw_event_mem_stru           *pst_event_mem;
    frw_event_stru               *pst_event;
    oal_wireless_dev_stru        *pst_wdev;
    hmac_p2p_listen_expired_stru *pst_expired;

    if (OAL_PTR_NULL == pst_hmac_vap || OAL_PTR_NULL == pst_hmac_vap->pst_net_device)
        return OAL_ERR_CODE_PTR_NULL;

    pst_wdev = pst_hmac_vap->pst_net_device->ieee80211_ptr;
    if (OAL_PTR_NULL == pst_wdev)
        return OAL_ERR_CODE_PTR_NULL;

    pst_mac_device = mac_res_get_dev(pst_hmac_vap->st_vap_base_info.uc_device_id);
    if (OAL_PTR_NULL == pst_mac_device)
        return OAL_ERR_CODE_PTR_NULL;

    pst_event_mem = FRW_EVENT_ALLOC(OAL_SIZEOF(hmac_p2p_listen_expired_stru));
    if (OAL_PTR_NULL == pst_event_mem)
        return OAL_FAIL;

    pst_event = (frw_event_stru *)pst_event_mem->puc_data;
    FRW_EVENT_HDR_INIT(&(pst_event->st_event_hdr),
                       FRW_EVENT_TYPE_HOST_CTX,
                       HMAC_HOST_CTX_EVENT_SUB_TYPE_LISTEN_EXPIRED,
                       OAL_SIZEOF(hmac_p2p_listen_expired_stru),
                       FRW_EVENT_PIPELINE_STAGE_0,
                       pst_hmac_vap->st_vap_base_info.uc_chip_id,
                       pst_hmac_vap->st_vap_base_info.uc_device_id,
                       pst_hmac_vap->st_vap_base_info.uc_vap_id);

    pst_expired = (hmac_p2p_listen_expired_stru *)(pst_event->auc_event_data);
    pst_expired->st_listen_channel = pst_mac_device->st_p2p_info.st_listen_channel;
    pst_expired->pst_wdev          = pst_wdev;

    frw_event_dispatch_event(pst_event_mem);
    FRW_EVENT_FREE(pst_event_mem);
    return OAL_SUCC;
}

oal_uint32 hmac_p2p_send_listen_expired_to_device(hmac_vap_stru *pst_hmac_vap)
{
    mac_vap_stru     *pst_mac_vap;
    hmac_device_stru *pst_hmac_device;
    oal_uint8         auc_wire[112];
    oal_uint32        ul_ret;

    /* Compile-time wire layout checks against 4.9 firmware ABI (arm64 LP64) */
    BUILD_BUG_ON(OAL_SIZEOF(mac_p2p_info_stru) != 112);
    BUILD_BUG_ON(OAL_SIZEOF(mac_cfg_add_vap_param_stru) != 24);
    BUILD_BUG_ON(offsetof(mac_cfg_add_vap_param_stru, en_p2p_mode) != 5);
    BUILD_BUG_ON(OAL_SIZEOF(mac_cfg_start_vap_param_stru) != 16);
    BUILD_BUG_ON(offsetof(mac_cfg_start_vap_param_stru, en_p2p_mode) != 4);
    BUILD_BUG_ON(OAL_SIZEOF(mac_cfg_staion_id_param_stru) != 8);
    BUILD_BUG_ON(offsetof(mac_cfg_staion_id_param_stru, en_p2p_mode) != 6);
    BUILD_BUG_ON(OAL_SIZEOF(mac_scan_req_stru) != 520);
    BUILD_BUG_ON(offsetof(mac_scan_req_stru, uc_scan_func) != 502);
    BUILD_BUG_ON(offsetof(mac_scan_req_stru, uc_vap_id) != 503);

    if (OAL_PTR_NULL == pst_hmac_vap)
        return OAL_ERR_CODE_PTR_NULL;

    pst_mac_vap = &pst_hmac_vap->st_vap_base_info;
    /* dmac_config_cancel_remain_on_channel ignores puc_param; send zeroed 4.9 size (no host pointers). */
    OAL_MEMZERO(auc_wire, OAL_SIZEOF(auc_wire));
    ul_ret = hmac_config_send_event(pst_mac_vap,
                                    WLAN_CFGID_CFG80211_CANCEL_REMAIN_ON_CHANNEL,
                                    OAL_SIZEOF(auc_wire),
                                    auc_wire);

    pst_hmac_device = hmac_res_get_mac_dev(pst_mac_vap->uc_device_id);
    if (OAL_LIKELY(OAL_PTR_NULL != pst_hmac_device)) {
        if (pst_hmac_device->st_scan_mgmt.st_scan_record_mgmt.uc_vap_id == pst_mac_vap->uc_vap_id) {
            if (OAL_TRUE == pst_hmac_device->st_scan_mgmt.st_scan_timeout.en_is_registerd)
                FRW_TIMER_IMMEDIATE_DESTROY_TIMER(&(pst_hmac_device->st_scan_mgmt.st_scan_timeout));
            pst_hmac_device->st_scan_mgmt.en_is_scanning = OAL_FALSE;
        }
    }
    return ul_ret;
}

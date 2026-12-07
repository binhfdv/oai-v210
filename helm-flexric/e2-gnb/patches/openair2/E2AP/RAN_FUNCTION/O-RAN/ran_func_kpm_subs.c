/*
 * Licensed to the OpenAirInterface (OAI) Software Alliance under one or more
 * contributor license agreements.  See the NOTICE file distributed with
 * this work for additional information regarding copyright ownership.
 * The OpenAirInterface Software Alliance licenses this file to You under
 * the OAI Public License, Version 1.1  (the "License"); you may not use this file
 * except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.openairinterface.org/?page_id=698
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *-------------------------------------------------------------------------------
 * For more information about the OpenAirInterface (OAI) Software Alliance:
 *      contact@openairinterface.org
 */

#include "ran_func_kpm_subs.h"

/* RRC.ConnMean reads the CU-CP's RRC UE tree accumulators (RC.nrrrc[0]). */
#include "openair2/RRC/NR/nr_rrc_defs.h"

#include <search.h>
#include <string.h>

/* measurements that need to store values from previous reporting period have a limitation
   when it comes to multiple subscriptions to the same UEs; ric_req_id is unique per subscription */
typedef struct uldlcounter {
  uint32_t dl;
  uint32_t ul;
} uldlcounter_t;

static uldlcounter_t last_pdcp_sdu_total_bytes[MAX_MOBILES_PER_GNB] = {0};

static nr_pdcp_statistics_t get_pdcp_stats_per_drb(const uint32_t rrc_ue_id, const int rb_id)
{
  nr_pdcp_statistics_t pdcp = {0};
  const int srb_flag = 0;

  // Get PDCP stats for specific DRB
  const bool rc = nr_pdcp_get_statistics(rrc_ue_id, srb_flag, rb_id, &pdcp);
  assert(rc == true && "Cannot get PDCP stats\n");

  return pdcp;
}

/* 3GPP TS 28.522 - section 5.1.2.1.1.1
  note: this measurement is calculated as per spec */
static meas_record_lst_t fill_DRB_PdcpSduVolumeDL(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  // Get PDCP stats per DRB
  const int rb_id = 1;  // at the moment, only 1 DRB is supported
  nr_pdcp_statistics_t pdcp = get_pdcp_stats_per_drb(ue_info.rrc_ue_id, rb_id);

  meas_record.value = INTEGER_MEAS_VALUE;

  // Get DL data volume delivered to PDCP layer
  meas_record.int_val = (pdcp.rxsdu_bytes - last_pdcp_sdu_total_bytes[ue_idx].dl)*8/1000;   // [kb]
  last_pdcp_sdu_total_bytes[ue_idx].dl = pdcp.rxsdu_bytes;

  return meas_record;
}

/* 3GPP TS 28.522 - section 5.1.2.1.2.1
  note: this measurement is calculated as per spec */
static meas_record_lst_t fill_DRB_PdcpSduVolumeUL(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  // Get PDCP stats per DRB
  const int rb_id = 1;  // at the moment, only 1 DRB is supported
  nr_pdcp_statistics_t pdcp = get_pdcp_stats_per_drb(ue_info.rrc_ue_id, rb_id);

  meas_record.value = INTEGER_MEAS_VALUE;

  // Get UL data volume delivered from PDCP layer
  meas_record.int_val = (pdcp.txsdu_bytes - last_pdcp_sdu_total_bytes[ue_idx].ul)*8/1000;   // [kb]
  last_pdcp_sdu_total_bytes[ue_idx].ul = pdcp.txsdu_bytes;

  return meas_record;
}

#if defined (NGRAN_GNB_DU)
static uldlcounter_t last_rlc_pdu_total_bytes[MAX_MOBILES_PER_GNB] = {0};
static uldlcounter_t last_total_prbs[MAX_MOBILES_PER_GNB] = {0};

/* Per-metric independent state for TB layer metrics.
   Each fill_* function has its own last-value array to avoid cross-contamination
   when multiple TB metrics are subscribed simultaneously. */
static uint64_t last_tb_dl_init[MAX_MOBILES_PER_GNB] = {0};
static uint64_t last_tb_dl_init_err[MAX_MOBILES_PER_GNB] = {0};
static uint64_t last_tb_dl_sum[MAX_MOBILES_PER_GNB][8] = {0};
static uint64_t last_tb_dl_errors[MAX_MOBILES_PER_GNB] = {0};
static uint64_t last_tb_ul_init[MAX_MOBILES_PER_GNB] = {0};
static uint64_t last_tb_ul_init_err[MAX_MOBILES_PER_GNB] = {0};
static uint64_t last_tb_ul_sum[MAX_MOBILES_PER_GNB][8] = {0};
static uint64_t last_tb_ul_errors[MAX_MOBILES_PER_GNB] = {0};

/* Per-metric state for RLC drop/loss rate metrics. */
typedef struct { uint32_t dd; uint32_t total; } pkt_ctr_t;
static pkt_ctr_t last_rlc_dl_drop[MAX_MOBILES_PER_GNB] = {0};
static pkt_ctr_t last_rlc_ul_drop[MAX_MOBILES_PER_GNB] = {0};

static nr_rlc_statistics_t get_rlc_stats_per_drb(const rnti_t rnti, const int rb_id)
{
  nr_rlc_statistics_t rlc = {0};
  const int srb_flag = 0;

  // Get RLC stats for specific DRB
  const bool rc = nr_rlc_get_statistics(rnti, srb_flag, rb_id, &rlc);
  assert(rc == true && "Cannot get RLC stats\n");

  // Activate average sojourn time at the RLC buffer for specific DRB
  nr_rlc_activate_avg_time_to_tx(rnti, rb_id+3, 1);

  return rlc;
}

/* 3GPP TS 28.522 - section 5.1.3.3.3
  note: by default this measurement is calculated for previous 100ms (openair2/LAYER2/nr_rlc/nr_rlc_entity.c:118, 173, 213); please, update according to your needs */
static meas_record_lst_t fill_DRB_RlcSduDelayDl(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, __attribute__((unused))const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  // Get RLC stats per DRB
  const int rb_id = 1;  // at the moment, only 1 DRB is supported
  nr_rlc_statistics_t rlc = get_rlc_stats_per_drb(ue_info.ue->rnti, rb_id);

  meas_record.value = REAL_MEAS_VALUE;

  // Get the value of sojourn time at the RLC buffer
  meas_record.real_val = rlc.txsdu_avg_time_to_tx;  // [μs]

  return meas_record;
}

/* 3GPP TS 28.522 - section 5.1.1.3.1
  note: per spec, average UE throughput in DL (taken into consideration values from all UEs, and averaged)
        here calculated as: UE specific throughput in DL */
static meas_record_lst_t fill_DRB_UEThpDl(__attribute__((unused))const label_info_lst_t label, uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  // Get RLC stats per DRB
  const int rb_id = 1;  // at the moment, only 1 DRB is supported
  nr_rlc_statistics_t rlc = get_rlc_stats_per_drb(ue_info.ue->rnti, rb_id);
  meas_record.value = REAL_MEAS_VALUE;

  // Calculate DL Thp
  meas_record.real_val = (double)(rlc.txpdu_bytes - last_rlc_pdu_total_bytes[ue_idx].dl)*8/gran_period_ms;  // [kbps]
  last_rlc_pdu_total_bytes[ue_idx].dl = rlc.txpdu_bytes;

  return meas_record;
}

/* 3GPP TS 28.522 - section 5.1.1.3.3
  note: per spec, average UE throughput in UL (taken into consideration values from all UEs, and averaged)
        here calculated as: UE specific throughput in UL */
static meas_record_lst_t fill_DRB_UEThpUl(__attribute__((unused))const label_info_lst_t label, uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  // Get RLC stats per DRB
  const int rb_id = 1;  // at the moment, only 1 DRB is supported
  nr_rlc_statistics_t rlc = get_rlc_stats_per_drb(ue_info.ue->rnti, rb_id);

  meas_record.value = REAL_MEAS_VALUE;

  // Calculate UL Thp
  meas_record.real_val = (double)(rlc.rxpdu_bytes - last_rlc_pdu_total_bytes[ue_idx].ul)*8/gran_period_ms;  // [kbps]
  last_rlc_pdu_total_bytes[ue_idx].ul = rlc.rxpdu_bytes;

  return meas_record;
}

/* 3GPP TS 28.522 - section 5.1.1.2.1
  note: per spec, DL PRB usage [%] = (total used PRBs for DL traffic / total available PRBs for DL traffic) * 100
        here calculated as: aggregated DL PRBs (t) - aggregated DL PRBs (t-gran_period) */
static meas_record_lst_t fill_RRU_PrbTotDl(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  meas_record.value = INTEGER_MEAS_VALUE;

  // Get the number of DL PRBs
  meas_record.int_val = ue_info.ue->mac_stats.dl.total_rbs - last_total_prbs[ue_idx].dl;   // [PRBs]
  last_total_prbs[ue_idx].dl = ue_info.ue->mac_stats.dl.total_rbs;

  return meas_record;
}

/* 3GPP TS 28.522 - section 5.1.1.2.2
  note: per spec, UL PRB usage [%] = (total used PRBs for UL traffic / total available PRBs for UL traffic) * 100
        here calculated as: aggregated UL PRBs (t) - aggregated UL PRBs (t-gran_period) */
static meas_record_lst_t fill_RRU_PrbTotUl(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  meas_record.value = INTEGER_MEAS_VALUE;

  // Get the number of UL PRBs
  meas_record.int_val = ue_info.ue->mac_stats.ul.total_rbs - last_total_prbs[ue_idx].ul;   // [PRBs]
  last_total_prbs[ue_idx].ul = ue_info.ue->mac_stats.ul.total_rbs;

  return meas_record;
}

/* 3GPP TS 28.552 - section 5.1.1.6.1
  Total number of initially transmitted DL TBs (HARQ round 0). */
static meas_record_lst_t fill_TB_TotNbrDlInitial(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  meas_record.value = INTEGER_MEAS_VALUE;

  uint64_t cur = ue_info.ue->mac_stats.dl.rounds[0];
  meas_record.int_val = (int32_t)(cur - last_tb_dl_init[ue_idx]);
  last_tb_dl_init[ue_idx] = cur;

  return meas_record;
}

/* 3GPP TS 28.552 - section 5.1.1.6.3
  Number of initial DL TB errors: TBs that required a first retransmission (HARQ round 1 count delta). */
static meas_record_lst_t fill_TB_IntialErrNbrDl(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  meas_record.value = INTEGER_MEAS_VALUE;

  uint64_t cur = ue_info.ue->mac_stats.dl.rounds[1];
  meas_record.int_val = (int32_t)(cur - last_tb_dl_init_err[ue_idx]);
  last_tb_dl_init_err[ue_idx] = cur;

  return meas_record;
}

/* 3GPP TS 28.552 - section 5.1.1.6.2
  Total DL TB transmissions summed across all HARQ rounds. */
static meas_record_lst_t fill_TB_TotNbrDl_sum(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  meas_record.value = INTEGER_MEAS_VALUE;

  uint64_t total = 0;
  for (int r = 0; r < 8; r++) {
    uint64_t cur = ue_info.ue->mac_stats.dl.rounds[r];
    total += cur - last_tb_dl_sum[ue_idx][r];
    last_tb_dl_sum[ue_idx][r] = cur;
  }
  meas_record.int_val = (int32_t)total;

  return meas_record;
}

/* 3GPP TS 28.552 - section 5.1.1.6.4
  Number of DL TBs that failed after all HARQ retransmissions (residual errors). */
static meas_record_lst_t fill_TB_ResidualErrNbrDl(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  meas_record.value = INTEGER_MEAS_VALUE;

  uint64_t cur = ue_info.ue->mac_stats.dl.errors;
  meas_record.int_val = (int32_t)(cur - last_tb_dl_errors[ue_idx]);
  last_tb_dl_errors[ue_idx] = cur;

  return meas_record;
}

/* 3GPP TS 28.552 - section 5.1.1.6.5
  Total number of initially transmitted UL TBs (HARQ round 0). */
static meas_record_lst_t fill_TB_TotNbrUlInit(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  meas_record.value = INTEGER_MEAS_VALUE;

  uint64_t cur = ue_info.ue->mac_stats.ul.rounds[0];
  meas_record.int_val = (int32_t)(cur - last_tb_ul_init[ue_idx]);
  last_tb_ul_init[ue_idx] = cur;

  return meas_record;
}

/* 3GPP TS 28.552 - section 5.1.1.6.7
  Number of initial UL TB errors: TBs that required a first retransmission. */
static meas_record_lst_t fill_TB_ErrNbrUlInitial(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  meas_record.value = INTEGER_MEAS_VALUE;

  uint64_t cur = ue_info.ue->mac_stats.ul.rounds[1];
  meas_record.int_val = (int32_t)(cur - last_tb_ul_init_err[ue_idx]);
  last_tb_ul_init_err[ue_idx] = cur;

  return meas_record;
}

/* 3GPP TS 28.552 - section 5.1.1.6.6
  Total UL TB transmissions summed across all HARQ rounds. */
static meas_record_lst_t fill_TB_TotNbrUl_sum(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  meas_record.value = INTEGER_MEAS_VALUE;

  uint64_t total = 0;
  for (int r = 0; r < 8; r++) {
    uint64_t cur = ue_info.ue->mac_stats.ul.rounds[r];
    total += cur - last_tb_ul_sum[ue_idx][r];
    last_tb_ul_sum[ue_idx][r] = cur;
  }
  meas_record.int_val = (int32_t)total;

  return meas_record;
}

/* 3GPP TS 28.552 - section 5.1.1.6.8
  Number of UL TBs that failed after all HARQ retransmissions (residual errors). */
static meas_record_lst_t fill_TB_ResidualErrNbrUl(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  meas_record.value = INTEGER_MEAS_VALUE;

  uint64_t cur = ue_info.ue->mac_stats.ul.errors;
  meas_record.int_val = (int32_t)(cur - last_tb_ul_errors[ue_idx]);
  last_tb_ul_errors[ue_idx] = cur;

  return meas_record;
}

/* 3GPP TS 28.552 - section 5.1.3.1.2
  DL RLC packet drop rate expressed in units of 1/1000 (per mille). */
static meas_record_lst_t fill_DRB_RlcPacketDropRateDl(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  const int rb_id = 1;  // at the moment, only 1 DRB is supported
  nr_rlc_statistics_t rlc = get_rlc_stats_per_drb(ue_info.ue->rnti, rb_id);

  meas_record.value = INTEGER_MEAS_VALUE;

  uint32_t delta_drop  = rlc.txpdu_dd_pkts - last_rlc_dl_drop[ue_idx].dd;
  uint32_t delta_total = rlc.txpdu_pkts    - last_rlc_dl_drop[ue_idx].total;
  last_rlc_dl_drop[ue_idx].dd    = rlc.txpdu_dd_pkts;
  last_rlc_dl_drop[ue_idx].total = rlc.txpdu_pkts;

  meas_record.int_val = (delta_total > 0) ? (int32_t)((delta_drop * 1000) / delta_total) : 0;

  return meas_record;
}

/* 3GPP TS 28.552 - section 5.1.3.1.3
  UL RLC packet loss rate expressed in units of 1/1000 (per mille). */
static meas_record_lst_t fill_DRB_PacketLossRateUl(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  const int rb_id = 1;  // at the moment, only 1 DRB is supported
  nr_rlc_statistics_t rlc = get_rlc_stats_per_drb(ue_info.ue->rnti, rb_id);

  meas_record.value = INTEGER_MEAS_VALUE;

  uint32_t delta_drop  = rlc.rxpdu_dd_pkts - last_rlc_ul_drop[ue_idx].dd;
  uint32_t delta_total = rlc.rxpdu_pkts    - last_rlc_ul_drop[ue_idx].total;
  last_rlc_ul_drop[ue_idx].dd    = rlc.rxpdu_dd_pkts;
  last_rlc_ul_drop[ue_idx].total = rlc.rxpdu_pkts;

  meas_record.int_val = (delta_total > 0) ? (int32_t)((delta_drop * 1000) / delta_total) : 0;

  return meas_record;
}

/* 3GPP TS 28.552 - section 5.1.3.2.1
  Current RLC DL head-of-line (HOL) delay in microseconds. */
static meas_record_lst_t fill_DRB_RlcSduLatencyDl(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, __attribute__((unused))const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  const int rb_id = 1;  // at the moment, only 1 DRB is supported
  nr_rlc_statistics_t rlc = get_rlc_stats_per_drb(ue_info.ue->rnti, rb_id);

  meas_record.value = INTEGER_MEAS_VALUE;
  meas_record.int_val = (int32_t)rlc.txsdu_wt_us;  // [μs]

  return meas_record;
}

/* 3GPP TS 28.552 - section 5.1.1.8.1
  Mean number of RRC-connected UEs in the granularity period (instantaneous snapshot). */
/* Previous-cycle accumulators, so we report the average over THIS report
   period rather than since-boot. Same delta idiom as last_tb_* above. */
static uint64_t last_rrc_conn_sum = 0;
static uint64_t last_rrc_conn_samples = 0;
/* RRC.ConnMean is cell-wide but is reported in every UE's record. The delta
   state above is global, so it must be advanced once per indication: the
   first UE computes the value, the other UEs of the same indication get
   that same value. Computing it per UE made the 2nd+ UE see no new samples
   and fall back to the since-boot average. */
static meas_record_lst_t last_rrc_conn_mean = {.value = INTEGER_MEAS_VALUE, .int_val = 0};

static meas_record_lst_t fill_RRC_ConnMean(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, __attribute__((unused))const size_t ue_idx)
{
  if (ue_info.report_idx != 0)
    return last_rrc_conn_mean;

  meas_record_lst_t meas_record = {0};

  meas_record.value = INTEGER_MEAS_VALUE;

  /* RRC lives on the CU-CP; the UE count is sampled once per second by
     nr_rrc_sample_conn_count() into these running accumulators. */
  const gNB_RRC_INST *rrc = RC.nrrrc[0];
  if (rrc == NULL) {
    meas_record.int_val = 0;
    last_rrc_conn_mean = meas_record;
    return meas_record;
  }

  const uint64_t sum = rrc->rrc_conn_count_sum;
  const uint64_t samples = rrc->rrc_conn_count_samples;

  const uint64_t d_sum = sum - last_rrc_conn_sum;
  const uint64_t d_samples = samples - last_rrc_conn_samples;

  last_rrc_conn_sum = sum;
  last_rrc_conn_samples = samples;

  if (d_samples > 0) {
    /* +d_samples/2 rounds to nearest instead of truncating. */
    meas_record.int_val = (d_sum + d_samples / 2) / d_samples;
  } else if (samples > 0) {
    /* No new sample landed inside this report period (report faster than the
       1 s sampler): fall back to the since-boot average rather than report 0. */
    meas_record.int_val = (sum + samples / 2) / samples;
  } else {
    meas_record.int_val = 0;
  }

  last_rrc_conn_mean = meas_record;
  return meas_record;
}

/* 3GPP TS 28.552 - section 5.1.1.32
   Distribution of serving-cell SS-SINR from periodical RRC measurement
   reports, as a 1-D histogram over the TS 38.133 report level (0..127) -
   the simplest of the distribution metrics here: just distBinX, no second
   or third dimension and no per-beam label. Reads the RRC instance, so
   like RRC.ConnMean it is served by the CU-CP, not the DU. */
static meas_record_lst_t fill_MR_NRScSSSINR(const label_info_lst_t label,
                                            __attribute__((unused)) uint32_t gran_period_ms,
                                            __attribute__((unused)) cudu_ue_info_pair_t ue_info,
                                            __attribute__((unused)) const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  if (label.distBinX == NULL) {
    printf("[E2 AGENT][E2SM-KPM] MR.NRScSSSINR requested without distBinX label; "
           "TS 28.552 5.1.1.32 is a distribution with no aggregate value, reporting NO_VALUE\n");
    meas_record.value = NO_VALUE_MEAS_VALUE;
    return meas_record;
  }

  if (*label.distBinX > NR_KPM_SS_SINR_NB_LEVELS - 1) {
    printf("[E2 AGENT][E2SM-KPM] MR.NRScSSSINR: distBinX %u out of range [0..127], reporting NO_VALUE\n", *label.distBinX);
    meas_record.value = NO_VALUE_MEAS_VALUE;
    return meas_record;
  }

  const gNB_RRC_INST *rrc = RC.nrrrc[0];
  if (rrc == NULL) {
    meas_record.value = NO_VALUE_MEAS_VALUE;
    return meas_record;
  }

  meas_record.value = INTEGER_MEAS_VALUE;
  meas_record.int_val = rrc->ss_sinr_cell_dist[*label.distBinX];
  return meas_record;
}

/* 3GPP TS 28.552 - section 5.1.1.8.2
  Maximum number of RRC-connected UEs observed since the RIC first connected. */
static meas_record_lst_t fill_RRC_ConnMax(__attribute__((unused))const label_info_lst_t label, __attribute__((unused))uint32_t gran_period_ms, __attribute__((unused))cudu_ue_info_pair_t ue_info, __attribute__((unused))const size_t ue_idx)
{
  static int32_t rrc_conn_max = 0;
  meas_record_lst_t meas_record = {0};

  meas_record.value = INTEGER_MEAS_VALUE;

  int32_t count = 0;
  UE_iterator(RC.nrmac[0]->UE_info.list, ue) { (void)ue; count++; }
  if (count > rrc_conn_max)
    rrc_conn_max = count;
  meas_record.int_val = rrc_conn_max;

  return meas_record;
}

/* 3GPP TS 28.552 - section 5.1.1.12.1
   Distribution of PDSCH RBs across (layers, MCS table, MCS index).
   Unlike every other metric here, this one has no single aggregate value -
   the xApp requests one bin per distBinX/Y/Z label (8.3.11) and gets that
   bin's RB total back. The total is cumulative since the DU started (never
   reset, same as upstream); the xApp takes deltas between reports for a
   per-period distribution. bin_x = number of layers (1-indexed), bin_y = MCS table
   (1-indexed: 0=not used here, 1=table1, 2=table2, 3=table3), bin_z = MCS
   index (0-indexed, 0..31). */
static meas_record_lst_t fill_CARR_PDSCHMCSDist(const label_info_lst_t label,
                                                __attribute__((unused)) uint32_t gran_period_ms,
                                                __attribute__((unused)) cudu_ue_info_pair_t ue_info,
                                                __attribute__((unused)) const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  if (label.distBinX == NULL || label.distBinY == NULL || label.distBinZ == NULL) {
    printf("[E2 AGENT][E2SM-KPM] CARR.PDSCHMCSDist requested without distBinX/Y/Z labels; "
           "TS 28.552 5.1.1.12.1 defines no aggregate value, reporting NO_VALUE\n");
    meas_record.value = NO_VALUE_MEAS_VALUE;
    return meas_record;
  }

  const uint32_t bin_x = *label.distBinX;
  const uint32_t bin_y = *label.distBinY;
  const uint32_t bin_z = *label.distBinZ;

  if (bin_x < 1 || bin_x > NR_KPM_MAX_LAYERS || bin_y < 1 || bin_y > NR_KPM_NB_MCS_TABLE_DL || bin_z > NR_KPM_NB_MCS - 1) {
    printf("[E2 AGENT][E2SM-KPM] CARR.PDSCHMCSDist: bin out of range (X=%u Y=%u Z=%u), reporting NO_VALUE\n",
           bin_x, bin_y, bin_z);
    meas_record.value = NO_VALUE_MEAS_VALUE;
    return meas_record;
  }

  meas_record.value = INTEGER_MEAS_VALUE;
  meas_record.int_val = RC.nrmac[0]->pdsch_mcs_dist[bin_x - 1][bin_y - 1][bin_z];
  return meas_record;
}

/* 3GPP TS 28.552 - section 5.1.1.12.2
   Distribution of PUSCH transmissions across (layers, MCS table, MCS index),
   same shape as CARR.PDSCHMCSDist above. One real asymmetry, ported
   faithfully from upstream rather than "fixed": bin_y (MCS table) is
   1-indexed for PDSCH but 0-indexed for PUSCH, because the UL MCS table IDs
   themselves are 0, 1, 3 (2 is unused) rather than a clean 1..3 range - so
   there's no natural "+1" to apply here, unlike bin_x and PDSCH's bin_y. */
static meas_record_lst_t fill_CARR_PUSCHMCSDist(const label_info_lst_t label,
                                                __attribute__((unused)) uint32_t gran_period_ms,
                                                __attribute__((unused)) cudu_ue_info_pair_t ue_info,
                                                __attribute__((unused)) const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  if (label.distBinX == NULL || label.distBinY == NULL || label.distBinZ == NULL) {
    printf("[E2 AGENT][E2SM-KPM] CARR.PUSCHMCSDist requested without distBinX/Y/Z labels; "
           "TS 28.552 5.1.1.12.2 defines no aggregate value, reporting NO_VALUE\n");
    meas_record.value = NO_VALUE_MEAS_VALUE;
    return meas_record;
  }

  const uint32_t bin_x = *label.distBinX;
  const uint32_t bin_y = *label.distBinY;
  const uint32_t bin_z = *label.distBinZ;

  if (bin_x < 1 || bin_x > NR_KPM_MAX_LAYERS || bin_y > NR_KPM_NB_MCS_TABLE_UL - 1 || bin_z > NR_KPM_NB_MCS - 1) {
    printf("[E2 AGENT][E2SM-KPM] CARR.PUSCHMCSDist: bin out of range (X=%u Y=%u Z=%u), reporting NO_VALUE\n",
           bin_x, bin_y, bin_z);
    meas_record.value = NO_VALUE_MEAS_VALUE;
    return meas_record;
  }

  meas_record.value = INTEGER_MEAS_VALUE;
  meas_record.int_val = RC.nrmac[0]->pusch_mcs_dist[bin_x - 1][bin_y][bin_z];
  return meas_record;
}

/* 3GPP TS 28.552 - section 5.1.1.22.1
   Distribution of L1 SS-RSRP measurement reports across (SSB index, RSRP
   report level). Unlike the two MCS distributions, the bin is selected with
   a different label pair: distBinX is the RSRP level (0..127, required),
   and ssbIndex is the SSB index (0..63, OPTIONAL). If ssbIndex is given,
   returns that one SSB's count; if omitted, sums across all 64 SSBs for
   that level - lets the xApp ask for one beam's distribution or the
   cell-wide one without needing 64 separate subscriptions. Our tree holds
   this cell-wide, same as the two MCS distributions (RC.nrmac[0], DU-only),
   unlike upstream which registers this one outside the DU-only metric list;
   that only works there because of their cells[]/du_stats split, which this
   fork doesn't have, so it stays in kpm_meas_du/kpm_meas_gnb below. */
static meas_record_lst_t fill_L1M_SS_RSRP(const label_info_lst_t label,
                                          __attribute__((unused)) uint32_t gran_period_ms,
                                          __attribute__((unused)) cudu_ue_info_pair_t ue_info,
                                          __attribute__((unused)) const size_t ue_idx)
{
  meas_record_lst_t meas_record = {0};

  if (label.distBinX == NULL) {
    printf("[E2 AGENT][E2SM-KPM] L1M.SS-RSRP requested without distBinX label; "
           "TS 28.552 5.1.1.22.1 is a distribution with no aggregate value, reporting NO_VALUE\n");
    meas_record.value = NO_VALUE_MEAS_VALUE;
    return meas_record;
  }

  if (*label.distBinX > NR_KPM_SS_RSRP_NB_LEVELS - 1) {
    printf("[E2 AGENT][E2SM-KPM] L1M.SS-RSRP: distBinX %u out of range [0..127], reporting NO_VALUE\n", *label.distBinX);
    meas_record.value = NO_VALUE_MEAS_VALUE;
    return meas_record;
  }
  const uint32_t level = *label.distBinX;

  uint64_t count = 0;
  if (label.ssbIndex != NULL) {
    const uint32_t ssb = *label.ssbIndex;
    if (ssb > NR_KPM_NB_SSB - 1) {
      printf("[E2 AGENT][E2SM-KPM] L1M.SS-RSRP: ssbIndex %u out of range [0..63], reporting NO_VALUE\n", ssb);
      meas_record.value = NO_VALUE_MEAS_VALUE;
      return meas_record;
    }
    count = RC.nrmac[0]->ss_rsrp_ssb_dist[ssb][level];
  } else {
    for (int s = 0; s < NR_KPM_NB_SSB; s++)
      count += RC.nrmac[0]->ss_rsrp_ssb_dist[s][level];
  }

  meas_record.value = INTEGER_MEAS_VALUE;
  meas_record.int_val = (uint32_t)count;
  return meas_record;
}
#endif

/* Per-UE history slots.
   The delta-based metrics above keep their previous-period value in arrays of
   MAX_MOBILES_PER_GNB entries. Those arrays used to be indexed by the UE's
   position in the current indication, which is not a stable identity: when a
   UE attaches or detaches, the UEs after it shift position and inherit another
   UE's history, so their first deltas come out wrong (or wrap around).
   Here each UE (by rrc_ue_id, which is the same for the UE at CU-CP, CU-UP and
   DU) is given a fixed slot for as long as it is reported. A new UE gets a free
   slot with its history zeroed; when all slots are taken, the slot of the UE
   reported least recently (one that has left) is reused. */
typedef struct {
  bool used;
  uint32_t rrc_ue_id;
  uint64_t last_seen;
} kpm_ue_slot_t;

static kpm_ue_slot_t kpm_ue_slots[MAX_MOBILES_PER_GNB] = {0};
static uint64_t kpm_ue_slot_clock = 0;

static void kpm_reset_ue_slot(const size_t s)
{
  memset(&last_pdcp_sdu_total_bytes[s], 0, sizeof(last_pdcp_sdu_total_bytes[s]));
#if defined (NGRAN_GNB_DU)
  memset(&last_rlc_pdu_total_bytes[s], 0, sizeof(last_rlc_pdu_total_bytes[s]));
  memset(&last_total_prbs[s], 0, sizeof(last_total_prbs[s]));
  last_tb_dl_init[s] = 0;
  last_tb_dl_init_err[s] = 0;
  memset(last_tb_dl_sum[s], 0, sizeof(last_tb_dl_sum[s]));
  last_tb_dl_errors[s] = 0;
  last_tb_ul_init[s] = 0;
  last_tb_ul_init_err[s] = 0;
  memset(last_tb_ul_sum[s], 0, sizeof(last_tb_ul_sum[s]));
  last_tb_ul_errors[s] = 0;
  memset(&last_rlc_dl_drop[s], 0, sizeof(last_rlc_dl_drop[s]));
  memset(&last_rlc_ul_drop[s], 0, sizeof(last_rlc_ul_drop[s]));
#endif
}

static size_t kpm_ue_slot(const uint32_t rrc_ue_id)
{
  const uint64_t now = ++kpm_ue_slot_clock;

  size_t free_slot = MAX_MOBILES_PER_GNB;
  size_t oldest_slot = 0;
  for (size_t s = 0; s < MAX_MOBILES_PER_GNB; s++) {
    if (kpm_ue_slots[s].used && kpm_ue_slots[s].rrc_ue_id == rrc_ue_id) {
      kpm_ue_slots[s].last_seen = now;
      return s;
    }
    if (!kpm_ue_slots[s].used) {
      if (free_slot == MAX_MOBILES_PER_GNB)
        free_slot = s;
    } else if (kpm_ue_slots[s].last_seen < kpm_ue_slots[oldest_slot].last_seen) {
      oldest_slot = s;
    }
  }

  const size_t s = free_slot != MAX_MOBILES_PER_GNB ? free_slot : oldest_slot;
  kpm_ue_slots[s] = (kpm_ue_slot_t){.used = true, .rrc_ue_id = rrc_ue_id, .last_seen = now};
  kpm_reset_ue_slot(s);
  return s;
}

static kv_measure_t lst_measure[] = {
  {.key = "DRB.PdcpSduVolumeDL", .value = fill_DRB_PdcpSduVolumeDL },
  {.key = "DRB.PdcpSduVolumeUL", .value = fill_DRB_PdcpSduVolumeUL },
#if defined (NGRAN_GNB_DU)
  {.key = "DRB.RlcSduDelayDl", .value =  fill_DRB_RlcSduDelayDl },
  {.key = "DRB.UEThpDl", .value =  fill_DRB_UEThpDl },
  {.key = "DRB.UEThpUl", .value =  fill_DRB_UEThpUl },
  {.key = "RRU.PrbTotDl", .value =  fill_RRU_PrbTotDl },
  {.key = "RRU.PrbTotUl", .value =  fill_RRU_PrbTotUl },
  {.key = "TB.TotNbrDlInitial", .value = fill_TB_TotNbrDlInitial },
  {.key = "TB.IntialErrNbrDl", .value = fill_TB_IntialErrNbrDl },
  {.key = "TB.TotNbrDl.sum", .value = fill_TB_TotNbrDl_sum },
  {.key = "TB.ResidualErrNbrDl", .value = fill_TB_ResidualErrNbrDl },
  {.key = "TB.TotNbrUlInit", .value = fill_TB_TotNbrUlInit },
  {.key = "TB.ErrNbrUlInitial", .value = fill_TB_ErrNbrUlInitial },
  {.key = "TB.TotNbrUl.sum", .value = fill_TB_TotNbrUl_sum },
  {.key = "TB.ResidualErrNbrUl", .value = fill_TB_ResidualErrNbrUl },
  {.key = "DRB.RlcPacketDropRateDl", .value = fill_DRB_RlcPacketDropRateDl },
  {.key = "DRB.PacketLossRateUl", .value = fill_DRB_PacketLossRateUl },
  {.key = "DRB.RlcSduLatencyDl", .value = fill_DRB_RlcSduLatencyDl },
  {.key = "RRC.ConnMean", .value = fill_RRC_ConnMean },
  {.key = "RRC.ConnMax", .value = fill_RRC_ConnMax },
  {.key = "CARR.PDSCHMCSDist", .value = fill_CARR_PDSCHMCSDist },
  {.key = "CARR.PUSCHMCSDist", .value = fill_CARR_PUSCHMCSDist },
  {.key = "L1M.SS-RSRP", .value = fill_L1M_SS_RSRP },
  {.key = "MR.NRScSSSINR", .value = fill_MR_NRScSSSINR },
#endif
};

void init_kpm_subs_data(void)
{
  const size_t ht_len = sizeof(lst_measure) / sizeof(lst_measure[0]);
  hcreate(ht_len);

  ENTRY kv_pair;

  for (size_t i = 0; i < ht_len; i++) {
    kv_pair.key = lst_measure[i].key;
    kv_pair.data = &lst_measure[i];
    hsearch(kv_pair, ENTER);
  }
}

meas_record_lst_t get_kpm_meas_value(char* kpm_meas_name, const label_info_lst_t label, uint32_t gran_period_ms, cudu_ue_info_pair_t ue_info, const size_t ue_idx)
{
  assert(kpm_meas_name != NULL);

  ENTRY search_entry = {.key = kpm_meas_name};
  ENTRY *found_entry = hsearch(search_entry, FIND);
  assert(found_entry != NULL && "Unsupported KPM measurement name");

  kv_measure_t *kv_found = (kv_measure_t *)found_entry->data;
  /* The fill functions index their per-UE history by this value: pass the
     UE's stable slot, not its position in the indication (ue_idx, still
     available as ue_info.report_idx). */
  (void)ue_idx;
  const size_t ue_slot = kpm_ue_slot(ue_info.rrc_ue_id);
  meas_record_lst_t meas_record = kv_found->value(label, gran_period_ms, ue_info, ue_slot);

  return meas_record;
}
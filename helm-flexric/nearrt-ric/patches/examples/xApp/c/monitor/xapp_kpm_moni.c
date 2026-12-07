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
 * distributed under the License is distributed on an "AS IS" BAS
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *-------------------------------------------------------------------------------
 * For more information about the OpenAirInterface (OAI) Software Alliance:
 *      contact@openairinterface.org
 */

#include "../../../../src/xApp/e42_xapp_api.h"
#include "../../../../src/util/alg_ds/alg/defer.h"
#include "../../../../src/util/time_now_us.h"
#include "../../../../src/util/alg_ds/ds/lock_guard/lock_guard.h"
#include "../../../../src/util/e.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>

static
uint64_t const period_ms = 1000;

static
pthread_mutex_t mtx;

// RAN UE ID of the UE being printed. OAI fills it with the RRC UE ID on the
// DU, CU-UP and CU-CP alike, so it links one UE across the nodes' reports.
static uint64_t g_cur_ran_ue_id;
static bool g_have_ran_ue_id;

static
void set_cur_ran_ue_id(uint64_t const* id)
{
  g_have_ran_ue_id = id != NULL;
  if (id != NULL)
    g_cur_ran_ue_id = *id;
}

static
void log_gnb_ue_id(ue_id_e2sm_t ue_id)
{
  if (ue_id.gnb.gnb_cu_ue_f1ap_lst != NULL) {
    for (size_t i = 0; i < ue_id.gnb.gnb_cu_ue_f1ap_lst_len; i++) {
      printf("UE ID type = gNB-CU, gnb_cu_ue_f1ap = %u\n", ue_id.gnb.gnb_cu_ue_f1ap_lst[i]);
    }
  } else {
    printf("UE ID type = gNB, amf_ue_ngap_id = %lu\n", ue_id.gnb.amf_ue_ngap_id);
  }
  set_cur_ran_ue_id(ue_id.gnb.ran_ue_id);
  if (ue_id.gnb.ran_ue_id != NULL) {
    printf("ran_ue_id = %lx\n", *ue_id.gnb.ran_ue_id); // RAN UE NGAP ID
  }
}

static
void log_du_ue_id(ue_id_e2sm_t ue_id)
{
  printf("UE ID type = gNB-DU, gnb_cu_ue_f1ap = %u\n", ue_id.gnb_du.gnb_cu_ue_f1ap);
  set_cur_ran_ue_id(ue_id.gnb_du.ran_ue_id);
  if (ue_id.gnb_du.ran_ue_id != NULL) {
    printf("ran_ue_id = %lx\n", *ue_id.gnb_du.ran_ue_id); // RAN UE NGAP ID
  }
}

static
void log_cuup_ue_id(ue_id_e2sm_t ue_id)
{
  printf("UE ID type = gNB-CU-UP, gnb_cu_cp_ue_e1ap = %u\n", ue_id.gnb_cu_up.gnb_cu_cp_ue_e1ap);
  set_cur_ran_ue_id(ue_id.gnb_cu_up.ran_ue_id);
  if (ue_id.gnb_cu_up.ran_ue_id != NULL) {
    printf("ran_ue_id = %lx\n", *ue_id.gnb_cu_up.ran_ue_id); // RAN UE NGAP ID
  }
}

typedef void (*log_ue_id)(ue_id_e2sm_t ue_id);

static
log_ue_id log_ue_id_e2sm[END_UE_ID_E2SM] = {
    log_gnb_ue_id, // common for gNB-mono, CU and CU-CP
    log_du_ue_id,
    log_cuup_ue_id,
    NULL,
    NULL,
    NULL,
    NULL,
};

typedef struct {
  double pdcp_dl, pdcp_ul, thp_dl, thp_ul, prb_dl, prb_ul, delay_dl;
} derived_buf_t;

static derived_buf_t g_derived_buf;

static
void reset_derived_buf(void)
{
  g_derived_buf.pdcp_dl = -1; g_derived_buf.pdcp_ul = -1;
  g_derived_buf.thp_dl = -1;  g_derived_buf.thp_ul = -1;
  g_derived_buf.prb_dl = -1;  g_derived_buf.prb_ul = -1;
  g_derived_buf.delay_dl = -1;
  g_have_ran_ue_id = false;
}

// The overhead tax needs PdcpSduVolume (CU-UP) and UEThp (DU), which come in
// different indications. Keep each UE's latest PDCP volumes from the CU-UP
// and pair them with the DU's throughput for the same RAN UE ID.
#define MAX_JOIN_UE 64

typedef struct {
  bool used;
  uint64_t ran_ue_id;
  double pdcp_dl, pdcp_ul;
  int64_t t_us;
} pdcp_join_t;

static pdcp_join_t g_pdcp[MAX_JOIN_UE];

static
void join_pdcp_volume(int64_t now_us)
{
  if (!g_have_ran_ue_id)
    return;
  derived_buf_t* b = &g_derived_buf;
  pdcp_join_t* slot = NULL;
  for (size_t i = 0; i < MAX_JOIN_UE && slot == NULL; i++)
    if (g_pdcp[i].used && g_pdcp[i].ran_ue_id == g_cur_ran_ue_id)
      slot = &g_pdcp[i];

  if (b->pdcp_dl >= 0 || b->pdcp_ul >= 0) {  // CU-UP report: remember it
    for (size_t i = 0; i < MAX_JOIN_UE && slot == NULL; i++)
      if (!g_pdcp[i].used)
        slot = &g_pdcp[i];
    if (slot == NULL)
      return;
    *slot = (pdcp_join_t){.used = true, .ran_ue_id = g_cur_ran_ue_id,
                          .pdcp_dl = b->pdcp_dl, .pdcp_ul = b->pdcp_ul, .t_us = now_us};
  } else if (slot != NULL && now_us - slot->t_us < 2500000) {  // DU report: use the CU-UP's last period
    b->pdcp_dl = slot->pdcp_dl;
    b->pdcp_ul = slot->pdcp_ul;
  }
}

// 3 compound KPIs computed purely from existing OAI-reported fields, no new E2SM-KPM subscription needed.
static
void print_derived_metrics(void)
{
  derived_buf_t const b = g_derived_buf;
  // 1. Retransmission/overhead tax: (UEThp - PdcpVol) / PdcpVol
  //    Valid when KPM granularity = 1s, so UEThp[kbps] numerically equals kb/period.
  if (b.pdcp_dl > 0 && b.thp_dl >= 0)
    printf("Derived.OverheadTaxDl = %.4f [ratio]\n", (b.thp_dl - b.pdcp_dl) / b.pdcp_dl);
  if (b.pdcp_ul > 0 && b.thp_ul >= 0)
    printf("Derived.OverheadTaxUl = %.4f [ratio]\n", (b.thp_ul - b.pdcp_ul) / b.pdcp_ul);
  // 2. Spectral efficiency: throughput per PRB used
  if (b.prb_dl > 0 && b.thp_dl >= 0)
    printf("Derived.SpectralEfficiencyDl = %.4f [kbps/PRB]\n", b.thp_dl / b.prb_dl);
  if (b.prb_ul > 0 && b.thp_ul >= 0)
    printf("Derived.SpectralEfficiencyUl = %.4f [kbps/PRB]\n", b.thp_ul / b.prb_ul);
  // 3. Delay-vs-load ratio: RLC delay normalized by DL PRB usage
  if (b.prb_dl > 0 && b.delay_dl >= 0)
    printf("Derived.DelayLoadRatioDl = %.4f [us/PRB]\n", b.delay_dl / b.prb_dl);
}

static
void log_int_value(byte_array_t name, meas_record_lst_t meas_record)
{
  if (cmp_str_ba("RRU.PrbTotDl", name) == 0) {
    printf("RRU.PrbTotDl = %d [PRBs]\n", meas_record.int_val);
    g_derived_buf.prb_dl = meas_record.int_val;
  } else if (cmp_str_ba("RRU.PrbTotUl", name) == 0) {
    printf("RRU.PrbTotUl = %d [PRBs]\n", meas_record.int_val);
    g_derived_buf.prb_ul = meas_record.int_val;
  } else if (cmp_str_ba("DRB.PdcpSduVolumeDL", name) == 0) {
    printf("DRB.PdcpSduVolumeDL = %d [kb]\n", meas_record.int_val);
    g_derived_buf.pdcp_dl = meas_record.int_val;
  } else if (cmp_str_ba("DRB.PdcpSduVolumeUL", name) == 0) {
    printf("DRB.PdcpSduVolumeUL = %d [kb]\n", meas_record.int_val);
    g_derived_buf.pdcp_ul = meas_record.int_val;
  } else if (cmp_str_ba("TB.TotNbrDlInitial", name) == 0) {
    printf("TB.TotNbrDlInitial = %d [TBs]\n", meas_record.int_val);
  } else if (cmp_str_ba("TB.IntialErrNbrDl", name) == 0) {
    printf("TB.IntialErrNbrDl = %d [TBs]\n", meas_record.int_val);
  } else if (cmp_str_ba("TB.TotNbrDl.sum", name) == 0) {
    printf("TB.TotNbrDl.sum = %d [TBs]\n", meas_record.int_val);
  } else if (cmp_str_ba("TB.ResidualErrNbrDl", name) == 0) {
    printf("TB.ResidualErrNbrDl = %d [TBs]\n", meas_record.int_val);
  } else if (cmp_str_ba("TB.TotNbrUlInit", name) == 0) {
    printf("TB.TotNbrUlInit = %d [TBs]\n", meas_record.int_val);
  } else if (cmp_str_ba("TB.ErrNbrUlInitial", name) == 0) {
    printf("TB.ErrNbrUlInitial = %d [TBs]\n", meas_record.int_val);
  } else if (cmp_str_ba("TB.TotNbrUl.sum", name) == 0) {
    printf("TB.TotNbrUl.sum = %d [TBs]\n", meas_record.int_val);
  } else if (cmp_str_ba("TB.ResidualErrNbrUl", name) == 0) {
    printf("TB.ResidualErrNbrUl = %d [TBs]\n", meas_record.int_val);
  } else if (cmp_str_ba("DRB.RlcPacketDropRateDl", name) == 0) {
    printf("DRB.RlcPacketDropRateDl = %d [1/1000]\n", meas_record.int_val);
  } else if (cmp_str_ba("DRB.PacketLossRateUl", name) == 0) {
    printf("DRB.PacketLossRateUl = %d [1/1000]\n", meas_record.int_val);
  } else if (cmp_str_ba("DRB.RlcSduLatencyDl", name) == 0) {
    printf("DRB.RlcSduLatencyDl = %d [μs]\n", meas_record.int_val);
  } else if (cmp_str_ba("RRC.ConnMean", name) == 0) {
    printf("RRC.ConnMean = %d [UEs]\n", meas_record.int_val);
  } else if (cmp_str_ba("RRC.ConnMax", name) == 0) {
    printf("RRC.ConnMax = %d [UEs]\n", meas_record.int_val);
  } else {
    printf("Measurement Name not yet supported\n");
  }
}

static
void log_real_value(byte_array_t name, meas_record_lst_t meas_record)
{
  if (cmp_str_ba("DRB.RlcSduDelayDl", name) == 0) {
    printf("DRB.RlcSduDelayDl = %.2f [μs]\n", meas_record.real_val);
    g_derived_buf.delay_dl = meas_record.real_val;
  } else if (cmp_str_ba("DRB.UEThpDl", name) == 0) {
    printf("DRB.UEThpDl = %.2f [kbps]\n", meas_record.real_val);
    g_derived_buf.thp_dl = meas_record.real_val;
  } else if (cmp_str_ba("DRB.UEThpUl", name) == 0) {
    printf("DRB.UEThpUl = %.2f [kbps]\n", meas_record.real_val);
    g_derived_buf.thp_ul = meas_record.real_val;
  } else {
    printf("Measurement Name not yet supported\n");
  }
}

static
void log_no_value(byte_array_t name, meas_record_lst_t meas_record)
{
  (void)meas_record;
  printf("%.*s = NO_VALUE\n", (int)name.len, (char const*)name.buf);
}

typedef void (*log_meas_value)(byte_array_t name, meas_record_lst_t meas_record);

static
log_meas_value get_meas_value[END_MEAS_VALUE] = {
    log_int_value,
    log_real_value,
    log_no_value,
};

static
void match_meas_name_type(meas_type_t meas_type, meas_record_lst_t meas_record)
{
  // Get the value of the Measurement
  assert(meas_record.value < END_MEAS_VALUE);
  get_meas_value[meas_record.value](meas_type.name, meas_record);
}

static
void match_id_meas_type(meas_type_t meas_type, meas_record_lst_t meas_record)
{
  (void)meas_type;
  (void)meas_record;
  assert(false && "ID Measurement Type not yet supported");
}

typedef void (*check_meas_type)(meas_type_t meas_type, meas_record_lst_t meas_record);

static
check_meas_type match_meas_type[END_MEAS_TYPE] = {
    match_meas_name_type,
    match_id_meas_type,
};

/////
// Distribution metrics (E2SM-KPM 8.3.11 distBinX/Y/Z labels)
//
// These have no single value: the xApp asks for one bin per label and the
// RAN answers with one record per label, in label order. The bins mirror
// the fill_*() functions in the RAN's ran_func_kpm_subs.c. The RAN keeps
// them cell-wide and cumulative since the DU/CU-CP started, so every UE of
// a Style 4 report carries the same values: they are printed for every UE
// (so each UE block has the same set of metrics), with the change since the
// previous indication - not since the previous UE of the same indication.
/////

typedef enum {
  DIST_PDSCH_MCS,
  DIST_PUSCH_MCS,
  DIST_SS_RSRP,
  DIST_SS_SINR,

  END_DIST
} dist_e;

typedef struct {
  char const* name;
  char const* unit;
  size_t len;              // number of bins (= labels) requested
  label_info_lst_t* lbl;   // template labels, deep-copied into each subscription
  uint32_t* prev;          // last cumulative value per bin
  bool have_prev;
  uint32_t* base;          // values at the previous indication: deltas are taken against these
  bool have_base;
} dist_t;

static
dist_t g_dist[END_DIST] = {
    [DIST_PDSCH_MCS] = {.name = "CARR.PDSCHMCSDist", .unit = "RBs"},
    [DIST_PUSCH_MCS] = {.name = "CARR.PUSCHMCSDist", .unit = "RBs"},
    [DIST_SS_RSRP] = {.name = "L1M.SS-RSRP", .unit = "reports"},
    [DIST_SS_SINR] = {.name = "MR.NRScSSSINR", .unit = "reports"},
};

static
uint16_t* new_u16(uint16_t v)
{
  uint16_t* p = ecalloc(1, sizeof(uint16_t));
  *p = v;
  return p;
}

static
void add_bin(dist_t* d, size_t* n, int x, int y, int z)
{
  label_info_lst_t* l = &d->lbl[(*n)++];
  l->distBinX = new_u16(x);
  if (y >= 0)
    l->distBinY = new_u16(y);
  if (z >= 0)
    l->distBinZ = new_u16(z);
}

// Number of MIMO layers to request MCS bins for. Each layer adds 96 bins to
// each of the two MCS distributions; RF simulator runs single layer.
static
int dist_layers(void)
{
  char const* env = getenv("KPM_DIST_LAYERS");
  int const n = env != NULL ? atoi(env) : 1;
  return n >= 1 && n <= 8 ? n : 1;
}

static
void init_dist_bins(void)
{
  int const layers = dist_layers();
  // PDSCH: X = layers (1-based), Y = MCS table (1-based: 1..3), Z = MCS (0..31)
  // PUSCH: X = layers (1-based), Y = MCS table ID (0, 1, 3; 2 is unused), Z = MCS
  int const ul_tables[] = {0, 1, 3};
  for (int m = DIST_PDSCH_MCS; m <= DIST_PUSCH_MCS; m++) {
    dist_t* d = &g_dist[m];
    d->lbl = ecalloc(layers * 3 * 32, sizeof(label_info_lst_t));
    size_t n = 0;
    for (int x = 1; x <= layers; x++)
      for (int t = 0; t < 3; t++)
        for (int z = 0; z < 32; z++)
          add_bin(d, &n, x, m == DIST_PDSCH_MCS ? t + 1 : ul_tables[t], z);
    d->len = n;
  }
  // SS-RSRP / SS-SINR: X = TS 38.133 report level (0..127). No ssbIndex for
  // SS-RSRP: the RAN then sums all SSBs, i.e. the cell-wide distribution.
  for (int m = DIST_SS_RSRP; m <= DIST_SS_SINR; m++) {
    dist_t* d = &g_dist[m];
    d->lbl = ecalloc(128, sizeof(label_info_lst_t));
    size_t n = 0;
    for (int x = 0; x < 128; x++)
      add_bin(d, &n, x, -1, -1);
    d->len = n;
  }
  for (int m = 0; m < END_DIST; m++) {
    g_dist[m].prev = ecalloc(g_dist[m].len, sizeof(uint32_t));
    g_dist[m].base = ecalloc(g_dist[m].len, sizeof(uint32_t));
  }
}

// Deep copy: free_kpm_sub_data() frees every subscription's labels.
static
label_info_lst_t cp_bin_label(label_info_lst_t const* src)
{
  label_info_lst_t dst = {0};
  dst.distBinX = new_u16(*src->distBinX);
  if (src->distBinY != NULL)
    dst.distBinY = new_u16(*src->distBinY);
  if (src->distBinZ != NULL)
    dst.distBinZ = new_u16(*src->distBinZ);
  return dst;
}

static
dist_t* find_dist(byte_array_t name)
{
  for (int m = 0; m < END_DIST; m++)
    if (cmp_str_ba(g_dist[m].name, name) == 0)
      return &g_dist[m];
  return NULL;
}

static
void print_bin_label(dist_t const* d, label_info_lst_t const* l)
{
  if (d == &g_dist[DIST_SS_RSRP]) // TS 38.133 Table 10.1.6.1-1: RSRP_n = [-157+n, -156+n) dBm
    printf(" L%u(%ddBm)", *l->distBinX, (int)*l->distBinX - 157);
  else if (d == &g_dist[DIST_SS_SINR]) // TS 38.133 Table 10.1.16.1-1: SS-SINR_n = [-23.5+n/2, -23+n/2) dB
    printf(" L%u(%.1fdB)", *l->distBinX, -23.5 + *l->distBinX / 2.0);
  else
    printf(" L%u/T%u/M%u", *l->distBinX, *l->distBinY, *l->distBinZ);
}

// One line per distribution: cumulative total, change since the previous
// indication and the mean bin of that change, then every non-zero bin as
// label=cumulative(+change).
static
void log_dist(dist_t* d, meas_info_format_1_lst_t const* info, meas_record_lst_t const* rec, size_t n, bool first_ue)
{
  if (n != d->len) {
    printf("%s: %zu records for %zu requested bins, skipped\n", d->name, n, d->len);
    return;
  }

  // New indication: the last values seen become the base for this
  // indication's deltas, and this indication's values become the last seen.
  // The other UEs of the same indication reuse the same base, so they print
  // the same deltas as the first UE.
  if (first_ue) {
    memcpy(d->base, d->prev, d->len * sizeof(uint32_t));
    d->have_base = d->have_prev;
    for (size_t j = 0; j < n; j++)
      d->prev[j] = rec[j].value == INTEGER_MEAS_VALUE ? rec[j].int_val : 0;
    d->have_prev = true;
  }

  uint64_t total = 0, delta = 0;
  double weighted = 0;
  size_t no_value = 0;
  for (size_t j = 0; j < n; j++) {
    if (rec[j].value != INTEGER_MEAS_VALUE) {
      no_value++;
      continue;
    }
    uint32_t const v = rec[j].int_val;
    uint32_t const dv = d->have_base && v >= d->base[j] ? v - d->base[j] : 0;
    label_info_lst_t const* l = &info->label_info_lst[j];
    // MCS index for the MCS distributions, report level otherwise
    uint32_t const key = l->distBinZ != NULL ? *l->distBinZ : *l->distBinX;
    total += v;
    delta += dv;
    weighted += (double)key * dv;
  }

  printf("%s = total %lu [%s, cumulative] delta %lu", d->name, total, d->unit, delta);
  if (delta > 0) {
    double const mean = weighted / delta;
    if (d == &g_dist[DIST_SS_RSRP])
      printf(" mean %.1f [dBm]", mean - 156.5);
    else if (d == &g_dist[DIST_SS_SINR])
      printf(" mean %.1f [dB]", -23.25 + mean / 2.0);
    else
      printf(" meanMCS %.2f", mean);
  }
  if (no_value > 0)
    printf(" NO_VALUE %zu", no_value);
  printf("\n  bins:");
  bool any = false;
  for (size_t j = 0; j < n; j++) {
    if (rec[j].value != INTEGER_MEAS_VALUE || rec[j].int_val == 0)
      continue;
    print_bin_label(d, &info->label_info_lst[j]);
    printf("=%u", rec[j].int_val);
    if (d->have_base && rec[j].int_val >= d->base[j])
      printf("(+%u)", rec[j].int_val - d->base[j]);
    any = true;
  }
  printf(any ? "\n" : " (all zero)\n");
}

// The RAN sends one record per (measurement, label), in the order of the
// measurement info list it echoes back - not one record per measurement.
static
void log_kpm_measurements(kpm_ind_msg_format_1_t const* msg_frm_1, bool first_ue)
{
  assert(msg_frm_1->meas_info_lst_len > 0 && "Cannot correctly print measurements");

  // UE Measurements per granularity period
  for (size_t j = 0; j < msg_frm_1->meas_data_lst_len; j++) {
    meas_data_lst_t const data_item = msg_frm_1->meas_data_lst[j];

    size_t r = 0;
    for (size_t i = 0; i < msg_frm_1->meas_info_lst_len && r < data_item.meas_record_len; i++) {
      meas_info_format_1_lst_t const* info = &msg_frm_1->meas_info_lst[i];
      meas_type_t const meas_type = info->meas_type;
      size_t const n_lbl = info->label_info_lst_len > 0 ? info->label_info_lst_len : 1;
      size_t const n = r + n_lbl <= data_item.meas_record_len ? n_lbl : data_item.meas_record_len - r;

      dist_t* d = meas_type.type == NAME_MEAS_TYPE ? find_dist(meas_type.name) : NULL;
      if (d != NULL && info->label_info_lst_len == n && info->label_info_lst[0].distBinX != NULL) {
        log_dist(d, info, &data_item.meas_record_lst[r], n, first_ue);
      } else {
        for (size_t k = 0; k < n; k++)
          match_meas_type[meas_type.type](meas_type, data_item.meas_record_lst[r + k]);
      }
      r += n;
    }

    if (data_item.incomplete_flag && *data_item.incomplete_flag == TRUE_ENUM_VALUE)
      printf("Measurement Record not reliable\n");
  }

}

static
void sm_cb_kpm(sm_ag_if_rd_t const* rd)
{
  assert(rd != NULL);
  assert(rd->type == INDICATION_MSG_AGENT_IF_ANS_V0);
  assert(rd->ind.type == KPM_STATS_V3_0);

  // Reading Indication Message Format 3
  kpm_ind_data_t const* ind = &rd->ind.kpm.ind;
  kpm_ric_ind_hdr_format_1_t const* hdr_frm_1 = &ind->hdr.kpm_ric_ind_hdr_format_1;
  kpm_ind_msg_format_3_t const* msg_frm_3 = &ind->msg.frm_3;

  int64_t const now = time_now_us();
  static int counter = 1;
  {
    lock_guard(&mtx);

#if defined KPM_V2_03
    // KPM v2.03 E2 nodes send collectStartTime in seconds (OAI ran_func_kpm.c)
    int64_t const start_us = (int64_t)hdr_frm_1->collectStartTime * 1000000;
#else
    int64_t const start_us = hdr_frm_1->collectStartTime;
#endif
    printf("\n%7d KPM ind_msg latency = %ld [μs]\n", counter, now - start_us); // xApp <-> E2 Node

    // Reported list of measurements per UE
    for (size_t i = 0; i < msg_frm_3->ue_meas_report_lst_len; i++) {
      reset_derived_buf();

      // log UE ID
      ue_id_e2sm_t const ue_id_e2sm = msg_frm_3->meas_report_per_ue[i].ue_meas_report_lst;
      ue_id_e2sm_e const type = ue_id_e2sm.type;
      if (type < END_UE_ID_E2SM && log_ue_id_e2sm[type] != NULL)
        log_ue_id_e2sm[type](ue_id_e2sm);
      else
        printf("UE ID type = %d (not printed)\n", type);

      // log measurements; cell-wide distributions are printed for every UE,
      // their deltas advanced once per indication (on the first UE)
      log_kpm_measurements(&msg_frm_3->meas_report_per_ue[i].ind_msg_format_1, i == 0);
      join_pdcp_volume(now);

      // log derived/compound metrics computed from the values above
      print_derived_metrics();
    }
    counter++;
  }
}

static
test_info_lst_t filter_predicate(test_cond_type_e type, test_cond_e cond, uint8_t sst, const uint32_t *sd)
{
  test_info_lst_t dst = {0};

  dst.test_cond_type = type;
  // It can only be TRUE_TEST_COND_TYPE so it does not matter the type
  // but ugly ugly...
  dst.S_NSSAI = TRUE_TEST_COND_TYPE;

  dst.test_cond = calloc(1, sizeof(test_cond_e));
  assert(dst.test_cond != NULL && "Memory exhausted");
  *dst.test_cond = cond;

  dst.test_cond_value = calloc(1, sizeof(test_cond_value_t));
  assert(dst.test_cond_value != NULL && "Memory exhausted");
  dst.test_cond_value->type = OCTET_STRING_TEST_COND_VALUE;

  dst.test_cond_value->octet_string_value = calloc(1, sizeof(byte_array_t));
  assert(dst.test_cond_value->octet_string_value != NULL && "Memory exhausted");
  // 1 byte = SST only (wildcard SD); 4 bytes = SST + 24-bit SD, per capture_sst_sd() on the RAN side.
  const size_t len_nssai = sd ? 4 : 1;
  dst.test_cond_value->octet_string_value->len = len_nssai;
  dst.test_cond_value->octet_string_value->buf = calloc(len_nssai, sizeof(uint8_t));
  assert(dst.test_cond_value->octet_string_value->buf != NULL && "Memory exhausted");
  dst.test_cond_value->octet_string_value->buf[0] = sst;
  if (sd) {
    dst.test_cond_value->octet_string_value->buf[1] = (*sd >> 16) & 0xff;
    dst.test_cond_value->octet_string_value->buf[2] = (*sd >> 8) & 0xff;
    dst.test_cond_value->octet_string_value->buf[3] = *sd & 0xff;
  }

  return dst;
}

static
label_info_lst_t fill_kpm_label(void)
{
  label_info_lst_t label_item = {0};

  label_item.noLabel = ecalloc(1, sizeof(enum_value_e));
  *label_item.noLabel = TRUE_ENUM_VALUE;

  return label_item;
}

static
kpm_act_def_format_1_t fill_act_def_frm_1(ric_report_style_item_t const* report_item)
{
  assert(report_item != NULL);

  kpm_act_def_format_1_t ad_frm_1 = {0};

  size_t const sz = report_item->meas_info_for_action_lst_len;

  // [1, 65535]
  ad_frm_1.meas_info_lst_len = sz;
  ad_frm_1.meas_info_lst = calloc(sz, sizeof(meas_info_format_1_lst_t));
  assert(ad_frm_1.meas_info_lst != NULL && "Memory exhausted");

  for (size_t i = 0; i < sz; i++) {
    meas_info_format_1_lst_t* meas_item = &ad_frm_1.meas_info_lst[i];
    // 8.3.9
    // Measurement Name
    meas_item->meas_type.type = NAME_MEAS_TYPE;
    meas_item->meas_type.name = copy_byte_array(report_item->meas_info_for_action_lst[i].name);

    // [1, 2147483647]
    // 8.3.11
    // Distribution metrics: one label per bin. Everything else: noLabel.
    dist_t const* d = find_dist(meas_item->meas_type.name);
    if (d != NULL) {
      meas_item->label_info_lst_len = d->len;
      meas_item->label_info_lst = ecalloc(d->len, sizeof(label_info_lst_t));
      for (size_t j = 0; j < d->len; j++)
        meas_item->label_info_lst[j] = cp_bin_label(&d->lbl[j]);
    } else {
      meas_item->label_info_lst_len = 1;
      meas_item->label_info_lst = ecalloc(1, sizeof(label_info_lst_t));
      meas_item->label_info_lst[0] = fill_kpm_label();
    }
  }

  // 8.3.8 [0, 4294967295]
  ad_frm_1.gran_period_ms = period_ms;

  // 8.3.20 - OPTIONAL
  ad_frm_1.cell_global_id = NULL;

#if defined KPM_V2_03 || defined KPM_V3_00
  // [0, 65535]
  ad_frm_1.meas_bin_range_info_lst_len = 0;
  ad_frm_1.meas_bin_info_lst = NULL;
#endif

  return ad_frm_1;
}

static
kpm_act_def_t fill_report_style_4(ric_report_style_item_t const* report_item)
{
  assert(report_item != NULL);
  assert(report_item->act_def_format_type == FORMAT_4_ACTION_DEFINITION);

  kpm_act_def_t act_def = {.type = FORMAT_4_ACTION_DEFINITION};

  // Fill matching condition
  // [1, 32768]
  act_def.frm_4.matching_cond_lst_len = 1;
  act_def.frm_4.matching_cond_lst = calloc(act_def.frm_4.matching_cond_lst_len, sizeof(matching_condition_format_4_lst_t));
  assert(act_def.frm_4.matching_cond_lst != NULL && "Memory exhausted");
  // Filter connected UEs by S-NSSAI criteria.
  // DU is configured with sst=1 for all slices (see charts/oai-5g-ran/oai-du-slice/values.yaml),
  // slices are distinguished by sd: slice1=0x000001, slice2=0x000005.
  // sd = NULL sends an SST-only S-NSSAI (wildcard SD), so UEs of every slice with this SST
  // are reported. Pass &sd instead to report a single slice. This only selects which UEs
  // appear in KPM reports; it does not affect slice scheduling.
  // EQUAL_TEST_COND is the only condition the RAN function implements (see ran_func_kpm.c asserts).
  test_cond_type_e const type = S_NSSAI_TEST_COND_TYPE; // CQI_TEST_COND_TYPE
  test_cond_e const condition = EQUAL_TEST_COND;
  uint8_t const sst = 1;
  act_def.frm_4.matching_cond_lst[0].test_info_lst = filter_predicate(type, condition, sst, NULL);

  // Fill Action Definition Format 1
  // 8.2.1.2.1
  act_def.frm_4.action_def_format_1 = fill_act_def_frm_1(report_item);

  return act_def;
}

typedef kpm_act_def_t (*fill_kpm_act_def)(ric_report_style_item_t const* report_item);

static
fill_kpm_act_def get_kpm_act_def[END_RIC_SERVICE_REPORT] = {
    NULL,
    NULL,
    NULL,
    fill_report_style_4,
    NULL,
};

static
kpm_sub_data_t gen_kpm_subs(kpm_ran_function_def_t const* ran_func)
{
  assert(ran_func != NULL);
  assert(ran_func->ric_event_trigger_style_list != NULL);

  kpm_sub_data_t kpm_sub = {0};

  // Generate Event Trigger
  assert(ran_func->ric_event_trigger_style_list[0].format_type == FORMAT_1_RIC_EVENT_TRIGGER);
  kpm_sub.ev_trg_def.type = FORMAT_1_RIC_EVENT_TRIGGER;
  kpm_sub.ev_trg_def.kpm_ric_event_trigger_format_1.report_period_ms = period_ms;

  // Generate Action Definition
  kpm_sub.sz_ad = 1;
  kpm_sub.ad = calloc(kpm_sub.sz_ad, sizeof(kpm_act_def_t));
  assert(kpm_sub.ad != NULL && "Memory exhausted");

  // Multiple Action Definitions in one SUBSCRIPTION message is not supported in this project
  // Multiple REPORT Styles = Multiple Action Definition = Multiple SUBSCRIPTION messages
  ric_report_style_item_t* const report_item = &ran_func->ric_report_style_list[0];
  ric_service_report_e const report_style_type = report_item->report_style_type;
  *kpm_sub.ad = get_kpm_act_def[report_style_type](report_item);

  return kpm_sub;
}

static
bool eq_sm(sm_ran_function_t const* elem, int const id)
{
  if (elem->id == id)
    return true;

  return false;
}

static
size_t find_sm_idx(sm_ran_function_t* rf, size_t sz, bool (*f)(sm_ran_function_t const*, int const), int const id)
{
  for (size_t i = 0; i < sz; i++) {
    if (f(&rf[i], id))
      return i;
  }

  assert(0 != 0 && "SM ID could not be found in the RAN Function List");
}

static
volatile sig_atomic_t g_stop = 0;

static
void sig_stop(int sig)
{
  (void)sig;
  g_stop = 1;
}

int main(int argc, char* argv[])
{
  fr_args_t args = init_fr_args(argc, argv);

  init_dist_bins();
  signal(SIGINT, sig_stop);
  signal(SIGTERM, sig_stop);

  // Init the xApp
  init_xapp_api(&args);
  sleep(1);

  e2_node_arr_xapp_t nodes = e2_nodes_xapp_api();
  defer({ free_e2_node_arr_xapp(&nodes); });

  assert(nodes.len > 0);

  printf("Connected E2 nodes = %d\n", nodes.len);

  pthread_mutexattr_t attr = {0};
  int rc = pthread_mutex_init(&mtx, &attr);
  assert(rc == 0);

  sm_ans_xapp_t* hndl = calloc(nodes.len, sizeof(sm_ans_xapp_t));
  assert(hndl != NULL);

  ////////////
  // START KPM
  ////////////
  int const KPM_ran_function = 2;

  for (size_t i = 0; i < nodes.len; ++i) {
    e2_node_connected_xapp_t* n = &nodes.n[i];

    size_t const idx = find_sm_idx(n->rf, n->len_rf, eq_sm, KPM_ran_function);
    assert(n->rf[idx].defn.type == KPM_RAN_FUNC_DEF_E && "KPM is not the received RAN Function");
    // if REPORT Service is supported by E2 node, send SUBSCRIPTION
    // e.g. OAI CU-CP
    if (n->rf[idx].defn.kpm.ric_report_style_list != NULL) {
      // Generate KPM SUBSCRIPTION message
      kpm_sub_data_t kpm_sub = gen_kpm_subs(&n->rf[idx].defn.kpm);

      hndl[i] = report_sm_xapp_api(&n->id, KPM_ran_function, &kpm_sub, sm_cb_kpm);
      assert(hndl[i].success == true);

      free_kpm_sub_data(&kpm_sub);
    }
  }
  ////////////
  // END KPM
  ////////////

  // Run until SIGINT/SIGTERM (pod stop) instead of a fixed sleep(1000),
  // which made the pod exit 0 every ~17 min and count up restarts.
  while (!g_stop)
    sleep(1);

  for (int i = 0; i < nodes.len; ++i) {
    // Remove the handle previously returned
    if (hndl[i].success == true)
      rm_report_sm_xapp_api(hndl[i].u.handle);
  }
  free(hndl);

  // Stop the xApp
  while (try_stop_xapp_api() == false)
    usleep(1000);

  printf("Test xApp run SUCCESSFULLY\n");
}

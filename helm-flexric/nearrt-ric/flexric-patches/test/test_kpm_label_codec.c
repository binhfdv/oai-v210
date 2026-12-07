/*
 * Round-trip test for the distBinX/Y/Z + ssbIndex measurement labels
 * (E2SM-KPM 8.3.11) added to FlexRIC's kpm_sm_v02.03 codec by
 * flexric-patches/. Encodes with the real ASN.1 (APER) encoder, decodes
 * with the real decoder, and checks the values and eq/cp/free helpers.
 *
 * Build (from a FlexRIC tree with the patches applied and kpm_sm_static built):
 *   gcc -o test_kpm_label_codec test_kpm_label_codec.c \
 *       build/src/sm/kpm_sm/kpm_sm_v02.03/libkpm_sm_static.a -lm -pthread \
 *       -DKPM_V2_03 && ./test_kpm_label_codec
 */

#include "src/sm/kpm_sm/kpm_sm_v02.03/enc/kpm_enc_asn.h"
#include "src/sm/kpm_sm/kpm_sm_v02.03/dec/kpm_dec_asn.h"
#include "src/sm/kpm_sm/kpm_sm_v02.03/ie/kpm_data_ie.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0, g_fail = 0;

static void check(const char *what, int ok)
{
  printf("  [%s] %s\n", ok ? "PASS" : "FAIL", what);
  ok ? g_pass++ : g_fail++;
}

static uint16_t *u16(uint16_t v)
{
  uint16_t *p = calloc(1, sizeof(*p));
  assert(p != NULL);
  *p = v;
  return p;
}

static label_info_lst_t no_label(void)
{
  label_info_lst_t l = {0};
  l.noLabel = calloc(1, sizeof(enum_value_e));
  *l.noLabel = TRUE_ENUM_VALUE;
  return l;
}

static label_info_lst_t bin3(uint16_t x, uint16_t y, uint16_t z)
{
  label_info_lst_t l = {0};
  l.distBinX = u16(x);
  l.distBinY = u16(y);
  l.distBinZ = u16(z);
  return l;
}

static meas_info_format_1_lst_t meas_info(const char *name, size_t n, label_info_lst_t const *labels)
{
  meas_info_format_1_lst_t m = {0};
  m.meas_type.type = NAME_MEAS_TYPE;
  m.meas_type.name.len = strlen(name);
  m.meas_type.name.buf = (uint8_t *)strdup(name);
  m.label_info_lst_len = n;
  m.label_info_lst = calloc(n, sizeof(label_info_lst_t));
  memcpy(m.label_info_lst, labels, n * sizeof(label_info_lst_t));
  return m;
}

/* 4 metrics: one plain (noLabel), a 3-D bin incl. MCS 0 (below the
   1..65535 root range -> APER extension), a 3-D bin at the top, and an
   RSRP level 0 + ssbIndex 5 pair. */
static size_t fill_meas_info(meas_info_format_1_lst_t **out)
{
  meas_info_format_1_lst_t *mi = calloc(3, sizeof(*mi));
  label_info_lst_t plain[] = {no_label()};
  label_info_lst_t pdsch[] = {bin3(1, 1, 0), bin3(1, 3, 31), bin3(8, 2, 9)};
  label_info_lst_t rsrp[2] = {{0}};
  rsrp[0].distBinX = u16(0);
  rsrp[0].ssbIndex = u16(5);
  rsrp[1].distBinX = u16(127);
  mi[0] = meas_info("RRC.ConnMean", 1, plain);
  mi[1] = meas_info("CARR.PDSCHMCSDist", 3, pdsch);
  mi[2] = meas_info("L1M.SS-RSRP", 2, rsrp);
  *out = mi;
  return 3;
}

static int labels_ok(meas_info_format_1_lst_t const *mi)
{
  label_info_lst_t const *p = mi[1].label_info_lst;
  label_info_lst_t const *r = mi[2].label_info_lst;
  return mi[0].label_info_lst[0].noLabel != NULL
      && mi[0].label_info_lst[0].distBinX == NULL
      && p[0].distBinX && *p[0].distBinX == 1 && *p[0].distBinY == 1 && *p[0].distBinZ == 0
      && p[1].distBinX && *p[1].distBinX == 1 && *p[1].distBinY == 3 && *p[1].distBinZ == 31
      && p[2].distBinX && *p[2].distBinX == 8 && *p[2].distBinY == 2 && *p[2].distBinZ == 9
      && r[0].distBinX && *r[0].distBinX == 0 && r[0].ssbIndex && *r[0].ssbIndex == 5 && r[0].distBinY == NULL
      && r[1].distBinX && *r[1].distBinX == 127 && r[1].ssbIndex == NULL;
}

static void test_action_def(void)
{
  printf("=== Action definition (xApp -> RAN) ===\n");
  kpm_act_def_t ad = {.type = FORMAT_1_ACTION_DEFINITION};
  ad.frm_1.meas_info_lst_len = fill_meas_info(&ad.frm_1.meas_info_lst);
  ad.frm_1.gran_period_ms = 1000;

  byte_array_t ba = kpm_enc_action_def_asn(&ad);
  check("encodes", ba.len > 0);
  kpm_act_def_t dec = kpm_dec_action_def_asn(ba.len, ba.buf);
  check("decoded labels match (incl. bin 0 and ssbIndex)", labels_ok(dec.frm_1.meas_info_lst));
  check("eq_kpm_action_def(original, decoded)", eq_kpm_action_def(&ad, &dec));

  kpm_act_def_t cp = cp_kpm_action_def(&dec);
  check("cp_kpm_action_def keeps labels", labels_ok(cp.frm_1.meas_info_lst));
  *cp.frm_1.meas_info_lst[1].label_info_lst[0].distBinZ = 1;
  check("eq detects a different distBinZ", !eq_kpm_action_def(&dec, &cp));

  free_kpm_action_def(&cp);
  free_kpm_action_def(&dec);
  free_kpm_action_def(&ad);
  free_byte_array(ba);
  check("free_kpm_action_def with distBin/ssbIndex labels", 1);
}

static void test_ind_msg(void)
{
  printf("=== Indication message (RAN -> xApp, labels echoed) ===\n");
  kpm_ind_msg_t msg = {.type = FORMAT_1_INDICATION_MESSAGE};
  kpm_ind_msg_format_1_t *f = &msg.frm_1;
  f->meas_info_lst_len = fill_meas_info(&f->meas_info_lst);
  /* one record per label: 1 + 3 + 2 */
  f->meas_data_lst_len = 1;
  f->meas_data_lst = calloc(1, sizeof(meas_data_lst_t));
  f->meas_data_lst[0].meas_record_len = 6;
  f->meas_data_lst[0].meas_record_lst = calloc(6, sizeof(meas_record_lst_t));
  uint32_t vals[6] = {2, 1760, 0, 39, 0, 7};
  for (int i = 0; i < 6; i++) {
    f->meas_data_lst[0].meas_record_lst[i].value = INTEGER_MEAS_VALUE;
    f->meas_data_lst[0].meas_record_lst[i].int_val = vals[i];
  }
  f->meas_data_lst[0].meas_record_lst[4].value = NO_VALUE_MEAS_VALUE;

  byte_array_t ba = kpm_enc_ind_msg_asn(&msg);
  check("encodes", ba.len > 0);
  kpm_ind_msg_t dec = kpm_dec_ind_msg_asn(ba.len, ba.buf);
  check("decoded labels match", labels_ok(dec.frm_1.meas_info_lst));
  meas_record_lst_t const *r = dec.frm_1.meas_data_lst[0].meas_record_lst;
  check("records keep their order and values",
        r[0].int_val == 2 && r[1].int_val == 1760 && r[3].int_val == 39 && r[5].int_val == 7
        && r[4].value == NO_VALUE_MEAS_VALUE);
  check("eq_kpm_ind_msg(original, decoded)", eq_kpm_ind_msg(&msg, &dec));

  free_kpm_ind_msg(&dec);
  free_kpm_ind_msg(&msg);
  free_byte_array(ba);
}

/* The bins the xApp actually requests (xapp_kpm_moni.c init_dist_bins()):
   PDSCH 96 + PUSCH 96 + SS-RSRP 128 + SS-SINR 128, plus 20 plain metrics.
   Far above the 4 KiB the KPM encoder used to allocate. */
static size_t fill_full_meas_info(meas_info_format_1_lst_t **out)
{
  size_t const n_plain = 20;
  meas_info_format_1_lst_t *mi = calloc(n_plain + 4, sizeof(*mi));
  label_info_lst_t plain[] = {no_label()};
  char name[32];
  for (size_t i = 0; i < n_plain; i++) {
    snprintf(name, sizeof(name), "TB.Metric%zu", i);
    plain[0] = no_label();
    mi[i] = meas_info(name, 1, plain);
  }
  label_info_lst_t mcs[96], lvl[128];
  int const ul_tables[] = {0, 1, 3};
  for (int m = 0; m < 2; m++) {
    size_t n = 0;
    for (int t = 0; t < 3; t++)
      for (int z = 0; z < 32; z++)
        mcs[n++] = bin3(1, m == 0 ? t + 1 : ul_tables[t], z);
    mi[n_plain + m] = meas_info(m == 0 ? "CARR.PDSCHMCSDist" : "CARR.PUSCHMCSDist", 96, mcs);
  }
  for (int m = 0; m < 2; m++) {
    for (int x = 0; x < 128; x++) {
      memset(&lvl[x], 0, sizeof(lvl[x]));
      lvl[x].distBinX = u16(x);
    }
    mi[n_plain + 2 + m] = meas_info(m == 0 ? "L1M.SS-RSRP" : "MR.NRScSSSINR", 128, lvl);
  }
  *out = mi;
  return n_plain + 4;
}

static void test_full_size(void)
{
  printf("=== Full-size messages (all bins the xApp requests) ===\n");
  kpm_act_def_t ad = {.type = FORMAT_1_ACTION_DEFINITION};
  ad.frm_1.meas_info_lst_len = fill_full_meas_info(&ad.frm_1.meas_info_lst);
  ad.frm_1.gran_period_ms = 1000;
  byte_array_t ba = kpm_enc_action_def_asn(&ad);
  printf("  action definition: %zu bytes\n", ba.len);
  check("action definition encodes", ba.len > 0);
  kpm_act_def_t dec = kpm_dec_action_def_asn(ba.len, ba.buf);
  check("and decodes to the same value", eq_kpm_action_def(&ad, &dec));
  free_kpm_action_def(&dec);
  free_byte_array(ba);

  /* Report Style 4, 2 UEs, each echoing every label with one record per label */
  size_t const n_ue = 2;
  kpm_ind_msg_t msg = {.type = FORMAT_3_INDICATION_MESSAGE};
  msg.frm_3.ue_meas_report_lst_len = n_ue;
  msg.frm_3.meas_report_per_ue = calloc(n_ue, sizeof(meas_report_per_ue_t));
  for (size_t u = 0; u < n_ue; u++) {
    meas_report_per_ue_t *r = &msg.frm_3.meas_report_per_ue[u];
    r->ue_meas_report_lst.type = GNB_DU_UE_ID_E2SM;
    r->ue_meas_report_lst.gnb_du.gnb_cu_ue_f1ap = u + 1;
    r->ue_meas_report_lst.gnb_du.ran_ue_id = calloc(1, sizeof(*r->ue_meas_report_lst.gnb_du.ran_ue_id));
    *r->ue_meas_report_lst.gnb_du.ran_ue_id = u + 1;
    kpm_ind_msg_format_1_t *f = &r->ind_msg_format_1;
    f->meas_info_lst_len = fill_full_meas_info(&f->meas_info_lst);
    size_t n_rec = 0;
    for (size_t i = 0; i < f->meas_info_lst_len; i++)
      n_rec += f->meas_info_lst[i].label_info_lst_len;
    f->meas_data_lst_len = 1;
    f->meas_data_lst = calloc(1, sizeof(meas_data_lst_t));
    f->meas_data_lst[0].meas_record_len = n_rec;
    f->meas_data_lst[0].meas_record_lst = calloc(n_rec, sizeof(meas_record_lst_t));
    for (size_t k = 0; k < n_rec; k++) {
      f->meas_data_lst[0].meas_record_lst[k].value = INTEGER_MEAS_VALUE;
      f->meas_data_lst[0].meas_record_lst[k].int_val = (uint32_t)(k * 7919u);
    }
  }
  ba = kpm_enc_ind_msg_asn(&msg);
  printf("  2-UE indication: %zu bytes (E2AP/SCTP limit 32768)\n", ba.len);
  check("2-UE indication > 4 KiB encodes (the encoder used to stop at 4 KiB)", ba.len > 4096);
  check("and stays well under the 32 KiB E2AP buffer", ba.len < 24 * 1024);
  kpm_ind_msg_t dmsg = kpm_dec_ind_msg_asn(ba.len, ba.buf);
  check("and decodes to the same value", eq_kpm_ind_msg(&msg, &dmsg));
  free_kpm_ind_msg(&dmsg);
  free_kpm_ind_msg(&msg);
  free_kpm_action_def(&ad);
  free_byte_array(ba);
}

int main(void)
{
  test_action_def();
  test_ind_msg();
  test_full_size();
  printf("\n=== SUMMARY: %d passed, %d failed ===\n", g_pass, g_fail);
  return g_fail == 0 ? 0 : 1;
}

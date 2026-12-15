/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan & multi-threaded seqlock stress suite for board-level
 * BLE Continuity multi-slot extended advertising and software RPA policy. */
#include "BluetoothContinuityRpa.h"

#ifndef SHENG_FREESTANDING_CHECK
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
#define CHECK(cond)                                                               \
  do {                                                                            \
    g_checks++;                                                                   \
    if (!(cond)) {                                                                \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
      exit(1);                                                                    \
    }                                                                             \
  } while (0)

static void test_mode_validation_and_clamping(void) {
  CHECK(sheng_bt_valid_rpa_mode(0));
  CHECK(sheng_bt_valid_rpa_mode(1));
  CHECK(sheng_bt_valid_rpa_mode(2));
  CHECK(!sheng_bt_valid_rpa_mode(-1));
  CHECK(!sheng_bt_valid_rpa_mode(3));
  CHECK(!sheng_bt_valid_rpa_mode(99));

  CHECK(sheng_bt_clamp_boot_rpa_mode(0u, false) == QBT_RPA_AUTO);
  CHECK(sheng_bt_clamp_boot_rpa_mode(0u, true) == QBT_RPA_OFF);
  CHECK(sheng_bt_clamp_boot_rpa_mode(1u, true) == QBT_RPA_AUTO);
  CHECK(sheng_bt_clamp_boot_rpa_mode(2u, true) == QBT_RPA_SEEDED);
  CHECK(sheng_bt_clamp_boot_rpa_mode(3u, true) == QBT_RPA_AUTO);
  CHECK(sheng_bt_clamp_boot_rpa_mode(0xffffffffu, true) == QBT_RPA_AUTO);

  CHECK(strcmp(sheng_bt_rpa_mode_name(QBT_RPA_OFF), "off") == 0);
  CHECK(strcmp(sheng_bt_rpa_mode_name(QBT_RPA_AUTO), "auto") == 0);
  CHECK(strcmp(sheng_bt_rpa_mode_name(QBT_RPA_SEEDED), "seeded") == 0);
  CHECK(strcmp(sheng_bt_rpa_mode_name(77u), "unknown") == 0);

  CHECK(strcmp(sheng_bt_irk_source_name(QBT_IRK_NONE), "none") == 0);
  CHECK(strcmp(sheng_bt_irk_source_name(QBT_IRK_LEARNED_HCI), "learned") == 0);
  CHECK(strcmp(sheng_bt_irk_source_name(QBT_IRK_EXPLICIT), "explicit") == 0);
  CHECK(strcmp(sheng_bt_irk_source_name(QBT_IRK_SEEDED), "seeded") == 0);
}

static void test_diag_formatter_bounds_and_zero_privacy_leak(void) {
  struct qbt_rpa_engine eng;
  struct qbt_adv_stats st;
  memset(&st, 0, sizeof(st));
  qbt_rpa_init(&eng);

  /* Secret IRK pattern: must NEVER appear anywhere in formatted diagnostics. */
  const uint8_t secret_irk[16] = {
    0xde,0xad,0xbe,0xef,0xca,0xfe,0xba,0xbe,0xed,0xce,0x13,0x37,0x42,0x99,0xaa,0x55
  };
  uint8_t rl_cmd[42];
  memset(rl_cmd, 0, sizeof(rl_cmd));
  rl_cmd[0] = 0x27; rl_cmd[1] = 0x20; rl_cmd[2] = 39;
  memcpy(rl_cmd + 26, secret_irk, 16);
  CHECK(!qbt_rpa_process_tx_cmd(&eng, rl_cmd, sizeof(rl_cmd), 1000ULL, &st));

  uint8_t p_cmd[28];
  memset(p_cmd, 0, sizeof(p_cmd));
  p_cmd[0] = 0x36; p_cmd[1] = 0x20; p_cmd[2] = 25;
  p_cmd[3] = 2; /* handle 2 */
  p_cmd[4] = 0x10; p_cmd[5] = 0x00; /* non-connectable */
  p_cmd[12] = 0x01;
  CHECK(!qbt_rpa_process_tx_cmd(&eng, p_cmd, sizeof(p_cmd), 2000ULL, &st));

  uint8_t a_cmd[10] = { 0x35, 0x20, 0x07, 2, 0x11, 0x22, 0x33, 0x44, 0x55, 0x06 };
  CHECK(qbt_rpa_process_tx_cmd(&eng, a_cmd, sizeof(a_cmd), 3000ULL, &st));
  CHECK(qbt_rpa_resolve_le(secret_irk, a_cmd + 4));

  uint8_t d_cmd[15] = {
    0x37, 0x20, 12, 2, 0x03, 0x01, 0x08, 0x07, 0xff, 0x4c, 0x00, 0x05, 0x02, 0x01, 0x02
  };
  CHECK(!qbt_rpa_process_tx_cmd(&eng, d_cmd, sizeof(d_cmd), 4000ULL, &st));

  uint8_t e_cmd[9] = { 0x39, 0x20, 6, 0x01, 1, 2, 0, 0, 0 };
  CHECK(!qbt_rpa_process_tx_cmd(&eng, e_cmd, sizeof(e_cmd), 5000ULL, &st));

  char full[SHENG_BT_ADV_DIAG_MAX];
  size_t len = sheng_bt_adv_format_diag(full, sizeof(full), &st);
  CHECK(len > 40u && len < sizeof(full));
  CHECK(strlen(full) == len);
  CHECK(strstr(full, "mode=auto") != NULL);
  CHECK(strstr(full, "irk=learned(1)") != NULL);
  CHECK(strstr(full, "sets=1/1(nc=1,rpa=1)") != NULL);
  CHECK(strstr(full, "mask=0x4/0x4/0x4/0x4") != NULL);
  CHECK(strstr(full, "addr=1/0/0/0") != NULL);
  CHECK(strstr(full, "cont=1/1") != NULL);

  /* Privacy assertion: no secret IRK fragment or upgraded address hex in output */
  CHECK(strstr(full, "dead") == NULL);
  CHECK(strstr(full, "beef") == NULL);
  CHECK(strstr(full, "cafe") == NULL);
  CHECK(strstr(full, "babe") == NULL);

  /* Truncation boundary sweep under ASan */
  CHECK(sheng_bt_adv_format_diag(NULL, 64u, &st) == 0u);
  CHECK(sheng_bt_adv_format_diag(full, 0u, &st) == 0u);
  for (size_t cap = 1u; cap <= len + 2u; ++cap) {
    char *tiny = (char *)malloc(cap);
    CHECK(tiny != NULL);
    memset(tiny, 0x7f, cap);
    size_t got = sheng_bt_adv_format_diag(tiny, cap, &st);
    CHECK(got < cap);
    CHECK(tiny[got] == '\0');
    CHECK(strlen(tiny) == got);
    if (cap <= len) {
      CHECK(got == cap - 1u);
      CHECK(memcmp(tiny, full, got) == 0);
    } else {
      CHECK(got == len);
      CHECK(strcmp(tiny, full) == 0);
    }
    free(tiny);
  }
}

struct StressShared {
  struct sheng_bt_adv_seqlock lock;
  volatile uint32_t done;
};

static void *reader_thread(void *arg) {
  struct StressShared *sh = (struct StressShared *)arg;
  uint64_t prev_upgraded = 0;
  char buf[SHENG_BT_ADV_DIAG_MAX];
  while (!__atomic_load_n(&sh->done, __ATOMIC_ACQUIRE)) {
    struct qbt_adv_stats snap;
    sheng_bt_adv_seqlock_read(&sh->lock, &snap);
    /* Invariant: rpa_upgraded is monotonically non-decreasing and always equals
     * set_rand_addrs in this workload (no torn struct reads!). */
    if (snap.rpa_upgraded < prev_upgraded || snap.rpa_upgraded != snap.set_rand_addrs) {
      fprintf(stderr, "FAIL: torn seqlock read upgraded=%llu prev=%llu set_addrs=%llu\n",
              (unsigned long long)snap.rpa_upgraded,
              (unsigned long long)prev_upgraded,
              (unsigned long long)snap.set_rand_addrs);
      exit(1);
    }
    prev_upgraded = snap.rpa_upgraded;
    size_t n = sheng_bt_adv_format_diag(buf, sizeof(buf), &snap);
    if (n == 0u || n >= sizeof(buf)) {
      fprintf(stderr, "FAIL: invalid formatted length %zu\n", n);
      exit(1);
    }
  }
  return NULL;
}

static void test_multithreaded_seqlock_stress(void) {
  struct StressShared sh;
  sheng_bt_adv_seqlock_init(&sh.lock);
  sh.done = 0u;

  struct qbt_rpa_engine eng;
  struct qbt_adv_stats st;
  memset(&st, 0, sizeof(st));
  qbt_rpa_init(&eng);

  uint8_t rl[42];
  memset(rl, 0, sizeof(rl));
  rl[0] = 0x27; rl[1] = 0x20; rl[2] = 39;
  for (unsigned i = 0; i < 16; ++i) rl[26 + i] = (uint8_t)(0x21u + i);
  (void)qbt_rpa_process_tx_cmd(&eng, rl, sizeof(rl), 10ULL, &st);
  sheng_bt_adv_seqlock_write(&sh.lock, &st);

  pthread_t r1, r2;
  CHECK(pthread_create(&r1, NULL, reader_thread, &sh) == 0);
  CHECK(pthread_create(&r2, NULL, reader_thread, &sh) == 0);

  for (unsigned iter = 1u; iter <= 1500u; ++iter) {
    uint8_t h = (uint8_t)(iter % 6u);
    uint8_t cmd[10] = {
      0x35, 0x20, 0x07, h,
      (uint8_t)iter, (uint8_t)(iter >> 8), 0x33, 0x44, 0x55, 0x09
    };
    CHECK(qbt_rpa_process_tx_cmd(&eng, cmd, sizeof(cmd), (uint64_t)iter * 1000ULL, &st));
    sheng_bt_adv_seqlock_write(&sh.lock, &st);
  }

  __atomic_store_n(&sh.done, 1u, __ATOMIC_RELEASE);
  CHECK(pthread_join(r1, NULL) == 0);
  CHECK(pthread_join(r2, NULL) == 0);

  struct qbt_adv_stats final_snap;
  sheng_bt_adv_seqlock_read(&sh.lock, &final_snap);
  CHECK(final_snap.rpa_upgraded == 1500u);
  CHECK(final_snap.set_rand_addrs == 1500u);
  qbt_rpa_wipe(&eng);
}

int main(void) {
  test_mode_validation_and_clamping();
  test_diag_formatter_bounds_and_zero_privacy_leak();
  test_multithreaded_seqlock_stress();
  printf("PASS: bluetooth_continuity_rpa_host (%d checks)\n", g_checks);
  return 0;
}
#else
/* Freestanding -ffreestanding -mgeneral-regs-only compile sanity check */
int sheng_freestanding_rpa_sanity(uint8_t addr_le[6]) {
  static const uint8_t kIrk[16] = {
    0x9b,0x7d,0x39,0x0a,0xa6,0x10,0x10,0x34,0x05,0xad,0xc8,0x57,0xa3,0x34,0x02,0xec
  };
  if (!qbt_rpa_generate_le(kIrk, 0x708194u, addr_le)) return -1;
  return qbt_rpa_resolve_le(kIrk, addr_le) ? 0 : -2;
}
#endif

#!/usr/bin/env python3
"""Verify TinyUSB DWC2 stale-suspend filtering and GINTMSK spinlock protection."""

from pathlib import Path
import os
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
PATCH = ROOT / "patches/tinyusb-0.19.0-dwc2-stale-suspend-irq.patch"
CMAKE = ROOT / "CMakeLists.txt"
DWC2_REL = Path("managed_components/espressif__tinyusb/src/portable/synopsys/dwc2")
COMPONENT_ROOT = Path(os.environ.get("JETKVM_TEST_COMPONENT_ROOT", str(ROOT)))

HARNESS = r"""
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TU_BIT(n) (1UL << (n))
#define TU_ATTR_PACKED __attribute__((packed))
#define TU_VERIFY_STATIC(cond, msg) _Static_assert(cond, msg)
#define CFG_TUD_DWC2_SLAVE_ENABLE 1

#include "dwc2_type.h"

enum {
  DCD_EVENT_BUS_RESET = 1,
  DCD_EVENT_UNPLUGGED,
  DCD_EVENT_SOF,
  DCD_EVENT_SUSPEND,
  DCD_EVENT_RESUME,
  TUSB_DIR_OUT = 0,
  TUSB_DIR_IN = 1,
};

static dwc2_regs_t s_regs;
#define DWC2_REG(rhport) ((void)(rhport), &s_regs)

static struct {
  bool sof_en;
} _dcd_data;

static int s_lock_depth;
static int s_task_locks;
static int s_isr_locks;
static int s_suspends;
static int s_resumes;
static int s_sofs;
static int s_enum_dones;
static int s_rxflvl_reads;

static void usbd_spin_lock(bool in_isr) {
  if (s_lock_depth != 0) abort();
  s_lock_depth = 1;
  if (in_isr) s_isr_locks++;
  else s_task_locks++;
}

static void usbd_spin_unlock(bool in_isr) {
  (void)in_isr;
  if (s_lock_depth != 1) abort();
  s_lock_depth = 0;
}

static void dwc2_remote_wakeup_delay(void) {
  if ((s_regs.dctl & DCTL_RWUSIG) == 0) abort();
}

static void handle_bus_reset(uint8_t rhport) { (void)rhport; }
static void handle_enum_done(uint8_t rhport) { (void)rhport; s_enum_dones++; }
static void handle_rxflvl_irq(uint8_t rhport) {
  (void)rhport;
  s_rxflvl_reads++;
  s_regs.gintsts &= ~GINTSTS_RXFLVL;
}
static void handle_ep_irq(uint8_t rhport, uint8_t dir) { (void)rhport; (void)dir; }
static void handle_incomplete_iso_in(uint8_t rhport) { (void)rhport; }

static void dcd_event_bus_signal(uint8_t rhport, uint32_t event, bool in_isr) {
  (void)rhport;
  if (!in_isr || s_lock_depth != 0) abort();
  if (event == DCD_EVENT_SUSPEND) s_suspends++;
  else if (event == DCD_EVENT_RESUME) s_resumes++;
}

static void dcd_event_sof(uint8_t rhport, uint32_t frame, bool in_isr) {
  (void)rhport;
  (void)frame;
  if (!in_isr || s_lock_depth != 0) abort();
  s_sofs++;
}

@FUNCTIONS@

int main(void) {
  memset(&s_regs, 0, sizeof(s_regs));
  s_regs.gintmsk = GINTMSK_ENUMDNEM | GINTMSK_WUIM;

  s_regs.gintsts = GINTSTS_ENUMDNE;
  dcd_int_handler(0);
  const int enum_cleared_susp = (s_regs.gintsts == GINTSTS_USBSUSP) ? 1 : 0;

  s_regs.gintsts = GINTSTS_USBSUSP;
  s_regs.dsts = DSTS_SUSPSTS;
  dcd_int_handler(0);
  if (s_suspends != 1 || (s_regs.gintmsk & GINTMSK_USBSUSPM) != 0) abort();

  const int task_locks_before = s_task_locks;
  dcd_remote_wakeup(0);
  const int wakeup_locked = (s_task_locks == task_locks_before + 1) ? 1 : 0;
  if ((s_regs.dctl & DCTL_RWUSIG) != 0 || (s_regs.gintmsk & GINTMSK_SOFM) == 0) abort();

  s_regs.dsts = 0;
  s_regs.gintsts = GINTSTS_SOF;
  dcd_int_handler(0);
  if (s_sofs != 1 || (s_regs.gintmsk & GINTMSK_SOFM) != 0 ||
      (s_regs.gintmsk & GINTMSK_USBSUSPM) == 0) abort();

  s_regs.dsts = 0;
  s_regs.gintsts = GINTSTS_USBSUSP;
  dcd_int_handler(0);
  const int stale_suspends = s_suspends - 1;
  const int usbsuspm_kept = (s_regs.gintmsk & GINTMSK_USBSUSPM) != 0 ? 1 : 0;

  const int suspends_before_real = s_suspends;
  s_regs.dsts = DSTS_SUSPSTS;
  s_regs.gintsts = GINTSTS_USBSUSP;
  dcd_int_handler(0);
  const int real_suspend_after = (s_suspends == suspends_before_real + 1 &&
                                  (s_regs.gintmsk & GINTMSK_USBSUSPM) == 0) ? 1 : 0;

  dcd_sof_enable(0, true);
  dcd_sof_enable(0, false);
  const int sof_toggle_locked = (s_task_locks == task_locks_before + 3) ? 1 : 0;

  s_regs.gintmsk |= GINTMSK_RXFLVLM;
  s_regs.gintsts = GINTSTS_RXFLVL;
  const int isr_locks_before_rx = s_isr_locks;
  dcd_int_handler(0);
  const int rxflvl_locked = (s_rxflvl_reads == 1 && s_isr_locks == isr_locks_before_rx + 2) ? 1 : 0;

  if (s_lock_depth != 0) abort();
  printf("%d%d%d%d%d%d%d\n",
         enum_cleared_susp,
         wakeup_locked,
         stale_suspends,
         usbsuspm_kept,
         real_suspend_after,
         sof_toggle_locked,
         rxflvl_locked);
  return 0;
}
"""


def extract_function(text: str, signature: str) -> str:
    begin = text.index(signature)
    return text[begin:text.index("\n}\n", begin) + 3]


cmake_text = CMAKE.read_text(encoding="utf-8")
iso_line = "apply_managed_component_patch(patches/tinyusb-0.19.0-dwc2-iso-in-retry.patch)"
patch_line = f"apply_managed_component_patch(patches/{PATCH.name})"
assert patch_line in cmake_text
assert cmake_text.index(iso_line) < cmake_text.index(patch_line)

patch_text = PATCH.read_text(encoding="utf-8")
assert "if (dwc2->dsts & DSTS_SUSPSTS)" in patch_text
assert "dwc2->daintmsk |= TU_BIT(epnum + DAINT_SHIFT(dir));" in patch_text

dwc2_dir = COMPONENT_ROOT / DWC2_REL
if not (dwc2_dir / "dcd_dwc2.c").is_file():
    print("SKIP TinyUSB DWC2 stale-suspend compile check: needs managed_components")
    raise SystemExit(0)

with tempfile.TemporaryDirectory() as directory:
    tmp = Path(directory)
    work_dir = tmp / DWC2_REL
    work_dir.mkdir(parents=True)
    shutil.copyfile(dwc2_dir / "dcd_dwc2.c", work_dir / "dcd_dwc2.c")
    shutil.copyfile(dwc2_dir / "dwc2_type.h", work_dir / "dwc2_type.h")

    if subprocess.run(
        ["git", "apply", "--reverse", "--check", str(PATCH)],
        cwd=tmp,
        capture_output=True,
    ).returncode == 0:
        subprocess.run(["git", "apply", "--reverse", str(PATCH)], cwd=tmp, check=True)

    for patched, expected in ((False, "0010000"), (True, "1101111")):
        if patched:
            subprocess.run(["git", "apply", str(PATCH)], cwd=tmp, check=True)
        body = (work_dir / "dcd_dwc2.c").read_text(encoding="utf-8")
        extracted = "\n\n".join(
            extract_function(body, sig)
            for sig in (
                "void dcd_remote_wakeup(uint8_t rhport)",
                "void dcd_sof_enable(uint8_t rhport, bool en)",
                "void dcd_int_handler(uint8_t rhport)",
            )
        )
        source = tmp / "test.c"
        binary = tmp / "test"
        source.write_text(HARNESS.replace("@FUNCTIONS@", extracted), encoding="utf-8")
        subprocess.run(
            ["cc", "-std=gnu11", "-Wall", "-Werror", f"-I{work_dir}", str(source), "-o", str(binary)],
            check=True,
        )
        output = subprocess.run([str(binary)], check=True, capture_output=True, text=True).stdout.strip()
        assert output == expected, (patched, output, expected)

print("TinyUSB DWC2 stale-suspend and GINTMSK spinlock patch: PASS")

# AMD Radeon microcode (Caicos: HD 6450 / 7450 / 8450; Turks: HD 6570 / 6670 / 7570 / 7670; Barts: HD 6790 / 6850 / 6870; Cedar: HD 5450 / 6350 / 7350)

From linux-firmware (`radeon/`), unmodified, under AMD's redistribution
licence (`LICENSE.radeon`: binary form only, notice reproduced, no reverse
engineering). Loaded by `kernel/radeon_gfx.c` into the card's command
processor (PFP, ME), run-list controller (RLC) and memory controller (MC,
only when the video BIOS has not started it already).

| file | what | dwords |
|------|------|--------|
| CAICOS_pfp.bin | command processor prefetch parser | 1120 |
| CAICOS_me.bin  | command processor micro engine    | 1376 |
| BTC_rlc.bin    | run-list controller (Barts, Turks, Caicos) | 768 |
| CAICOS_mc.bin  | memory controller sequencer       | 6024 |
| TURKS_pfp.bin  | Turks' prefetch parser            | 1120 |
| BARTS_pfp.bin  | Barts' prefetch parser            | 1120 |
| CEDAR_pfp.bin  | Cedar's prefetch parser           | 1120 |
| CEDAR_me.bin   | Cedar's micro engine              | 1376 |
| CEDAR_rlc.bin  | Cedar's run-list controller       | 768 |

Turks and Barts use CAICOS_me.bin and CAICOS_mc.bin: linux-firmware's
TURKS_me.bin, TURKS_mc.bin, BARTS_me.bin and BARTS_mc.bin are the same bytes
(SHA-256 37fa5fb7cdb13df94c9a64d7ba752b63119f063f64326b67ec54656cd184363b
for the ME, f88017d12951e68b8db2695350108f43b2bbac46fd4de525a1e2612540156a3d
for the MC), so they are not carried twice.

## Polaris 10 (RX 470 / 480 / 570 / 580)

From linux-firmware (`amdgpu/`), unmodified, under AMD's redistribution
licence (`LICENSE.amdgpu`: binary form only, notice reproduced, no reverse
engineering). Loaded by `kernel/polaris_gfx.c` straight into the graphics
engine's run-list controller and command processor, as Linux 4.19's
gfx_v8_0.c did with `amdgpu.fw_load_type=0`.

| file | what | dwords |
|------|------|--------|
| polaris10_pfp.bin | command processor prefetch parser | 4197 |
| polaris10_me.bin  | command processor micro engine    | 4197 |
| polaris10_ce.bin  | command processor constant engine | 2149 |
| polaris10_rlc.bin | run-list controller               | 4101 |
| polaris10_mec.bin | compute micro engine (MEC 1; MEC 2 runs the same: linux-firmware's polaris10_mec2.bin is the same bytes) | 65642 |
| polaris10_sdma.bin  | SDMA engine 0 (copies)          | 3109 |
| polaris10_sdma1.bin | SDMA engine 1                   | 3109 |

The compute and SDMA microcode is loaded by `kernel/polaris_rings.c`, as
Linux 4.19's gfx_v8_0.c and sdma_v3_0.c did with `amdgpu.fw_load_type=0`.

| file | what | bytes |
|------|------|-------|
| polaris10_smc.bin    | the SMC (power management controller), parts with the hard key | 130216 |
| polaris10_k_smc.bin  | the SMC, "kicker" parts (67DF revisions E0 / E3 / E4 / E5 / E7 / EF, 6FDF EF) | 130244 |
| polaris10_smc_sk.bin | the SMC, parts without the hard key | 130196 |

The SMC's firmware is loaded by `kernel/polaris_smc.c` only on
`gpu radeon power on`, as Linux 4.19's polaris10_smumgr.c loads it.

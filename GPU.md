# Graphics work

Implementation order: diagnostics, damage tracking, asynchronous commands,
frame presentation, VirGL, LLVMpipe. Hardware 3D and LLVMpipe are separate
ports; the existing GL renderers run on the CPU.

## 1. Diagnostics

Run `selftest gpu` for offscreen pixel, clipping, stride, overflow and live
framebuffer checks. Run `gpubench` for CPU memory-copy bandwidth and pixel
verification. It does not measure GPU rendering speed or display latency.
`lsgpu` also reports presentation bytes, copy time, driver updates, command
counts and timeouts. Counters are cumulative since boot.

Hosted verification: `cc -O2 tools/tests/test_gpu_surface.c gpu/gpu_surface.c -o /tmp/gpu-surface && /tmp/gpu-surface`.
Both kernel architectures build. The seven in-OS checks passed with QEMU
standard VGA, virtio-vga and VMware SVGA. `gpubench` checked pixels and the
shell help registry reported no missing pages or duplicate commands.

## 2. Damage tracking

The desktop compares 32x32 tiles against its previous frame in RAM, joins
adjacent changed tiles and copies only changed runs. Comparisons are exact;
there is no hash-collision risk and no video-memory readback. The shadow
is invalidated when the framebuffer or backbuffer changes. Allocation
failure falls back to the full copy. Software cursor erasure is explicit.
Virtual GPUs coalesce up to 32 rectangles and flush them on demand; direct
console drawing and the splash mark their writes. The old unconditional
full-screen refresh every 100 ms is gone.

`selftest gpu` adds unchanged-frame, edge-tile and separated-change checks.
The hosted checks pass with address/undefined-behavior sanitizers. Both
kernels link. A virtio desktop passes all checks, changes resolution,
returns to the console and reports no GPU timeouts. In one run 5 MiB
changed out of 74 MiB considered; actual savings depend on the workload.

## 3. Asynchronous virtual GPU updates

Virtio screen updates and cursor movement use owned DMA command slots and
return after notifying the device. Completions are polled by the existing
GPU task. Control-queue replies validate descriptor IDs, response sizes
and fence IDs before reusing storage. Backpressure retains a full update
for the next tick. Mode/resource changes drain queued DMA first. A stalled
queue is reset with bounded waits; DMA memory is retained on a failed reset.
Boot, panic and resource-control operations still use bounded synchronous
commands. VMware frame updates also enqueue and kick without waiting for
host completion; its cursor-definition control path remains synchronous.

`selftest gpu` on virtio sends three full batches of 31 requests, checks
owned-buffer lifetimes, matching fences and descriptor reuse. These pass
in 64-bit and 32-bit QEMU guests, before and after starting the desktop.
The 64-bit test also changes resolution with pending screen work. VMware
passes its 64-update drain test. Live virtio counters showed 31 requests
in flight, zero protocol errors and zero timeouts. Actual device-hang/reset
recovery has not been fault-injected in QEMU.

Use `GPU=virtio tools/dev.sh run` or `GPU=vmware tools/dev.sh run` to select
the display adapter. Standard VGA remains the default.

## 4. Frame presentation

The standard VGA/DISPI driver presents desktop frames through two video
pages when the mode fits in VRAM. It draws damage into the invisible page,
waits at most 20 ms for retrace, switches the scanout offset, then updates
the old front page while it is invisible. This retains incremental copies
on both pages. Write-combining stores are fenced before switching. The
software pointer is drawn on the visible page after presentation.

Unsupported modes and insufficient VRAM use the normal copy path. Intel
and standard VGA retrace waits have a deadline; a missing retrace signal
cannot hang the desktop. These waits and DISPI offset changes do not
constitute a universal tear-free guarantee across hypervisors or hardware.
`lsgpu` reports flips, retrace waits and retrace timeouts.

At the console, `selftest gpu` flips the current image twice, verifies every
pixel and restores the original visible page. With the desktop running it
skips that intrusive live check while retaining the offscreen checks.
The live test, desktop and mode changes pass on 32-bit and 64-bit QEMU.
A 4 MiB VGA at 1024x768 correctly falls back to copying. BIOS/QEMU S3
sleep/resume also passes after enabling page flipping; resume invalidates
the damage shadow so both video pages are restored by the next full frame.

## 5. VirGL / Mesa virtual 3D

The optional virtio feature exposes owned application contexts and resources
through SDK API 22. The kernel validates ownership, request sizes, resource
boxes and backing offsets; handles are never guest-controlled host pointers.
Limits are 32 contexts, 256 resources, 64 MiB per resource, 128 MiB total
backing and 512 KiB per command submission. Application exit releases its
contexts and resources. `lsgpu` reports current usage and quarantine state.

Mesa's new Banana winsys submits real VirGL commands and uses fenced
upload/readback for OSMesa windows. Three-dimensional submissions currently
wait for completion; desktop transfers and cursor motion remain asynchronous.
This is an initial readback-based backend: there is no direct rendering to
compositor textures, dma-buf import, native fence FD or hardware video API.
The GL test validates basic shaders and pixels, not full OpenGL conformance
or compatibility with every game.

Build and run:

```sh
ports/mesa/build.sh
GPU=virgl DISK=ports/mesa/build/gl3disk.img MEM=2G KVM=1 tools/dev.sh run
```

Inside Banana OS run `selftest virgl`. It checks the kernel transport,
installs the bundled `gl3test` and requires the actual VirGL renderer before
checking GLSL 3.30 shaders, interpolated colors and framebuffer readback.
The host needs QEMU's VirGL display support and a working OpenGL backend.
`GL_DISPLAY` overrides the default `gtk,gl=on`; automated runs retain an
EGL headless backend rather than replacing GL with a non-GL display.

`GALLIUM_DRIVER=softpipe` selects CPU rendering. The library automatically
falls back to softpipe when VirGL is unavailable. Mesa's OSMesa frontend
now chooses a supported depth/stencil format and handles a missing screen
without dereferencing it. The SDK example is in `sdk/examples/gl3test`;
`gl3test window` displays its animated triangle.

Validation: both kernels build. Repeated 64-bit QEMU GL runs passed shader
and pixel checks on an AMD Radeon host, before and after starting the
desktop. All resources were returned after each test. Standard VGA passed
the same OpenGL tests using softpipe. A full target rebuild compiled all
819 objects, and every strong library import resolved against the SDK.

## 6. LLVMpipe CPU rendering

The optional Mesa build includes LLVMpipe and its LLVM 18.1.8 JIT runtime.
It renders on the processor and works without a 3D GPU. VirGL remains the
first automatic choice when available; this build uses LLVMpipe as the
software fallback. `GALLIUM_DRIVER=softpipe` still selects the simpler renderer.

```sh
JOBS=6 LLVMPIPE=1 ports/mesa/build.sh
DISK=ports/mesa/build-llvmpipe/gl3disk.img MEM=2G KVM=1 tools/dev.sh run
```

Inside the OS, run `selftest llvmpipe`. It explicitly requires LLVMpipe and
checks its C++ runtime, restartable UTF-8 state, shader compilation,
interpolated triangle pixels and framebuffer readback. The 256 MiB test disk
contains both shared libraries; they can also be installed together in `/lib`.
The default Mesa build stays available without the LLVM dependency.

See [the LLVM port notes](ports/llvm/README.md) for dependencies, reproducible
build steps and runtime limits. This is an initial OSMesa renderer, with the
same CPU readback presentation interface as the other Mesa backends. It does
not add native GPU drivers, Vulkan, or an OpenGL conformance certification.

Validation: the clean LLVM target build compiled all 1156 selected objects,
and the Mesa target compiled all 926 objects. Both shared libraries passed
strong-import audits. QEMU passed shader/pixel checks with LLVMpipe using
both a baseline CPU (128-bit vectors) and an AVX CPU (256-bit vectors),
including repeated 256x256 draws and readbacks. Repeated runs before and
after starting the desktop passed; the LLVM-enabled library also passed
VirGL rendering and returned all host resources. The complete system suite
passed 247 checks with zero failures. Hosted surface and exhaustive UTF-8
checks passed under address/undefined-behavior sanitizers.

## 7. Intel 3D (gen 5 - 7.5): crocus

`gpu/gpu_i915.c` drives the render engine of Intel HD Graphics of the 1st
to 4th generation Core (GTT, aliasing PPGTT, legacy ring, forcewake, Linux's
workarounds, hang reset); `gpu/gpu_gem.c` implements the part of Linux's
i915 interface Mesa's crocus uses. Apps get a supported GPU by default (`gpu3d off`
turns it off and is kept); `gpu3d test`
checks the engine on the real GPU. Mesa with crocus:

```sh
CROCUS=1 ports/mesa/build.sh                 # or LLVMPIPE=1 CROCUS=1
tools/tests/crocus_host/run.sh               # crocus on the GPU model
cc -O1 -no-pie -w -I kernel -I drivers -I gpu -I fs -I gui -I tools/tests tools/tests/test_i915.c gpu/gpu_i915.c gpu/gpu_gem.c -o /tmp/i915 && /tmp/i915
```

No hardware contexts: every batch re-emits the whole state (the Banana patch
in `crocus_batch.c`). No aperture (GTT) maps, no PRIME or flink, no BLT ring.

## 8. AMD Radeon HD 5000 - 7000 (TeraScale 2): the HD 7450

Experimental, off unless `gpu experimental on` (kept in the settings); written
without the card at hand. Everything is checked against a model first
(`tools/tests/radeon_kms.sh`) and touches the card only after the firmware's
own state matches what the driver expects.

**The display (done).** `gpu/gpu_radeon.c` takes the CRTC that scans out
the firmware's framebuffer and adds the hardware pointer and vsync. On
Evergreen and Northern Islands (DCE 4 / 5: Cedar ... Cayman, the HD 7450 is
a Caicos) it also sets **modes**:

- The video BIOS comes from the ACPI VFCT table (UEFI), the PCI expansion
  ROM (turned on for a moment if the firmware disabled it, as Linux's
  `ni_read_disabled_bios`), or the legacy copy at 0xC0000 (BIOS boot) - and
  must carry the AtomBIOS signature and this card's PCI ids.
- Its command tables run in Linux's AtomBIOS interpreter, vendored in
  `third_party/radeon` (MIT, notices in `/usr/share/licenses/radeon`), with
  every read bounded by the image's size. It knows the opcodes only the later
  cards' BIOSes use too (amdgpu's MUL32, DIV32, PROCESSDS), and says when it
  meets one it does not know: the table fails. `gpu/radeon_atom.c` gives it
  the card's registers (MMIO, the I/O BAR, the memory controller's indirect
  ones) and reads what the BIOS describes: the display paths (connector,
  encoders, DDC line: `Object_Header`) and the pixel PLLs' limits
  (`FirmwareInfo`).
- The monitor's EDID is read through the BIOS's `ProcessI2cChannelTransaction`
  on each output's DDC line (`gpu/edid.c`: detailed, established and
  standard timings, the VESA DMT table); Settings > Screen offers its sizes
  that the output can clock (single-link DVI / HDMI 165 MHz, dual-link DVI
  330 MHz, VGA 400 MHz, and the BIOS's own maximum).
- `gpu/radeon_kms.c` sets one, as Linux's atombios_crtc.c / atombios_encoders.c:
  the output off; the CRTC locked, blanked and off; spread spectrum off; the
  pixel clock adjusted (`AdjustDisplayPll`), the PLL dividers computed
  (`radeon_compute_pll_avivo`'s search) and set (`SetPixelClock` 1.5 / 1.6:
  PPLL1 for even CRTCs, PPLL2 for odd); the timing (`SetCRTC_UsingDTDTiming`);
  the scanout surface (XRGB8888, linear, a framebuffer 64 MiB into video
  memory); the line buffer and DCE 5's DMIF buffers; then the encoder - a DIG
  engine and its UNIPHY transmitter for DVI / HDMI (single or dual link, DVI
  signalling), the DAC for VGA - and the CRTC back on.
- Not done: DisplayPort (link training - DP monitors keep the firmware's
  mode), HDMI audio and deep colour, spread spectrum, two monitors on one PLL.

`gpu radeon dump [folder]` saves the video BIOS, the display registers and
what the driver found (`/home/banana/radeon-report` by default): with them,
a problem on a real card can be replayed on the model.

**The 3D engine (started; Caicos, Turks, Barts, Cedar).** `gpu radeon 3d` brings up the 3D
engine of a Radeon HD 6450 / 7450 / 8450 (Caicos) - or of the HD 5450 /
6350 / 7350 (Cedar) that many cheap "HD 7450"s really are - as Linux's
`evergreen_startup` does, with Linux's own code for it
(`third_party/radeon/evergreen_gfx.c`, `r600_gfx.c`, `ni_gfx.c`, MIT) on
`gpu/radeon_gfx.c`:

- AMD's microcode, built in from linux-firmware (`firmware/amd`: CAICOS_pfp,
  CAICOS_me, BTC_rlc, CAICOS_mc; CEDAR_pfp, CEDAR_me, CEDAR_rlc; AMD's redistribution licence, shown in
  `/usr/share/licenses/radeon`). The memory controller's is loaded only on
  GDDR5 cards whose sequencer the video BIOS has not started.
- The GART: a 256 MiB window of system memory (the GTT) right after video
  memory in the memory controller's space, its page table 128 MiB into
  video memory (below that is the display's), every page the dummy one
  until bound (`rad_gart_bind`: valid, system, snooped, read / write).
- The engine's set-up (`evergreen_gpu_init`: pipes, SIMDs, backends, the
  tiling configuration), the run-list controller, the command processor's
  PFP and ME microcode, and a 64 KiB ring in video memory with a writeback
  page (read pointer, scratch registers, fences).
- Then it proves the engine runs: a scratch register set from the ring, a
  fence (`EVENT_WRITE_EOP`) written back, and an indirect buffer in system
  memory fetched through the GART that sets a scratch register. Any step
  failing stops the command processor, turns the GART off again and says
  which (lsgpu, `gpu radeon dump`).
- It measures the video memory: the engine writes 256 MiB, 512 MiB, 1 GiB...
  past a dword the CPU can see, and where the write shows up there the memory
  repeats. A BIOS that says 2 GiB on 1 GiB of chips (sold as 2 GB) is reported
  (lsgpu: "1024 MiB DDR3 (BIOS says 2048!)") and only the memory really there
  is used.
- `tools/tests/radeon_gfx.sh` runs all of it against a model command
  processor (ring, type 0 / 2 / 3 packets, writebacks, the page-table walk),
  checking the microcode uploaded word for word.

**OpenGL on it: Mesa's r600 (experimental, not yet run on the card).** With
`gpu experimental on` (the Radeon driving the screen), OpenGL apps - Java and
Minecraft too - draw on the Radeon:

- `gpu/radeon_drm.c` gives apps Linux's radeon interface on
  `/dev/dri/card0` (version 2.50): buffer objects in video memory (the
  part of it the CPU can see when the app maps the buffer, the rest
  otherwise) or in the GTT, mapped into the app; INFO about the chip; waits.
  TeraScale 2 has no per-process GPU address space, so every command stream
  goes through **Linux's own command checker** (`third_party/radeon/
  radeon_cs_check.c`, from evergreen_cs.c, MIT; the register whitelists
  generated from Linux's lists by `tools/radeon_regtable.py`): only the
  registers an app may set, every buffer address patched in from its
  relocation and checked against the buffer's size (surfaces, textures,
  vertex buffers, streamout). Then it runs as an indirect buffer on the
  3D ring, fenced per buffer. The 3D engine starts at the first app.
- Mesa's r600 driver and radeon winsys are in `libOSMesa.so` (`R600=1
  ports/mesa/build.sh`): `ports/mesa/banana/r600_screen.c` opens the
  device, libdrm's `radeon_surface.c` (MIT) lays out surfaces, and the
  winsys takes the address the kernel maps a buffer at; no DMA or video
  rings. r600's shader compiler is C++ with streams: libstdc++ is linked in
  as the LLVM port links it. OpenGL 4.5 core on Caicos / Cedar.
- The display's watermarks and priority marks (Linux's
  `evergreen_program_watermarks`, `third_party/radeon/evergreen_wm.c`) are
  programmed when the 3D engine starts and at each mode set, priority always
  on: without them the 3D engine's memory traffic starved the screen (it slid
  sideways and broke up into lines). The priority mark is computed in 64 bits
  (Linux's 20.12 product wraps at this card's 17 us latency).
- Order: r600 (only on a Radeon), then iris, crocus, VirGL, softpipe.
  `gpu3d off` sends apps back to the processor here too; `glinfo` shows the
  renderer ("AMD CAICOS").
- `tools/tests/radeon_host/run.sh` (in CI) runs the Linux build of r600 on
  the hosted kernel interface and the model card: an OpenGL 3.3 program
  (shaders, a texture, an FBO, 30 frames, glReadPixels) gets its context,
  and every one of its command streams is accepted by the checker and run,
  with no GPU access outside a buffer (the model does not draw, so the
  pixels are not checked). `tools/tests/radeon_gfx.sh drm` checks the
  interface itself, refusals included.

## 9. AMD Radeon RX 400 / 500 (Polaris): toward OpenGL - the RX 580

Experimental, `gpu experimental on`, written without the card at hand. Polaris
(GCN 4, DCE 11.2: the RX 460 ... 590) is Linux's **amdgpu**, not radeon: a
different 3D engine (GFX 8), memory controller (GMC 8, per-process GPU page
tables) and Mesa driver (radeonsi). The path follows section 8's: Linux's
kernel interface given to apps, Mesa's own driver above it, each step
checked against a model first.

**Done.**

- The display: the CRTC scanning out the firmware's framebuffer is taken
  (BAR 5 registers, DCE 11's CRTC blocks), with the hardware pointer
  (128-pixel rows) and vsync.
- The video BIOS: from the ACPI VFCT table, the PCI ROM (turned on as
  `vi_read_disabled_bios` does - its ROM_CNTL is an SMC register, through
  SMC_IND_INDEX_11 / DATA_11), the ROM chip itself through the SMC
  (`vi_read_bios_from_rom`), or 0xC0000. AtomBIOS runs as on TeraScale; the
  memory controller's indirect window the older parts' BIOS uses does not
  exist on Polaris and is refused. The outputs, PLL limits and the monitor's
  EDID are read (lsgpu); the memory's size and type (CONFIG_MEMSIZE,
  MC_SEQ_MISC0) and the graphics engine's state are shown.
- `gpu radeon dump` on Polaris saves the video BIOS, the memory controller's,
  the bus interface's and the display engine's registers, and the graphics
  engine's status - not the blocks whose data ports a read would advance.
- `tools/tests/radeon_kms.sh` checks it on a model: the families, the BIOS
  found and parsed for an RX 580's id, the MC window refused, the ROM turned
  on through the SMC with the old ROM_CNTL untouched.
- **Power management, stage 1: the PowerPlay table read**
  (`gpu/polaris_pm.c`, after Linux 4.19's process_pptables_v1_0.c, its
  layouts `third_party/amdgpu/pptable_v1_0.h`): read when the video BIOS is,
  nothing on the card changed. lsgpu shows the engine's and the memory's
  clock levels with their voltages (millivolts, or the leakage ID a chip's
  own voltage is worked out from - stage 2), the PCIe levels, the hard and
  overdrive limits, the power tune limits (TDP, TDC, the board's most, the
  temperature limits), the thermal controller and the fan's curve, how VDDC
  / VDDCI / MVDD are controlled (VoltageObjectInfo: SVI2, a GPIO table...),
  and whether the SMC runs firmware loaded into its RAM and in which mode.
  `tools/tests/polaris_pm.sh` (in CI) reads a model RX 580's BIOS - a
  PowerPlay table laid out with Linux's structures - and checks every value
  and the report, Tonga's records, PCIe levels past the engine's, broken
  tables refused, the SMC's two states.
- **Power management, stage 2a: the SMC's DPM table built** (not sent)
  (`gpu/polaris_dpm.c`, after Linux 4.19's smu7_hwmgr.c,
  polaris10_smumgr.c, smu_helper.c and ppatomctrl.c; the table's layout
  `third_party/amdgpu/smu74_discrete.h`): right after the PowerPlay table is
  read, the table the SMC's firmware runs DPM from (SMU74_Discrete_DpmTable)
  is filled in memory, in the SMC's byte order, as Linux fills it with its
  default features (deep sleep, ULV, the clock stretcher; no overdrive).
  The leakage IDs among the voltages are worked out for this chip with the
  BIOS's GetVoltageInfo (EVV, in 0.01 mV; 2 V or more, less than 0.5 V, or
  one left unknown, refuses the table), the dependency tables patched, the
  lookup table sorted; the
  rails' tables (VDDCI's GPIO patterns, the CAC voltages' VIDs); the
  engine, memory and PCIe levels - each engine level's PLL settings from the
  BIOS's ComputeMemoryEnginePLL (or Linux's own sums over the SMU_Info
  ranges), its voltage word, deep sleep divider, PCIe level; the memory's
  stutter and watermarks; the ACPI and boot levels, ULV (and a "kicker"
  part's VDDC phases from the SVI2 object), BAPM's limits, the regulator's
  configuration, the VRHot / AC-DC / thermal output pins, the BIF clock
  dividers. lsgpu shows the levels with their voltages, the boot state and
  the leakage voltages worked out. The card runs those two BIOS tables (as
  Linux does when it loads) and has a few registers read; nothing is
  written of this driver's own. `tools/tests/polaris_pm.sh` builds it from
  the model RX 580's BIOS (the two BIOS tables modelled) and checks the
  fields in the SMC's byte order, Linux's own PLL sums, a kicker part, EVV
  going wrong.
- **Power management, stage 2b: DPM started** - only on `gpu radeon power
  on` (Polaris 10: RX 470 / 480 / 570 / 580), never by itself: once the
  SMC's firmware is loaded the fan and the temperature limits are its, and
  only a restart gives them back to the BIOS. `gpu/polaris_smc.c` (after
  Linux 4.19's smu7_smumgr.c and polaris10_smumgr.c) reaches the SMC's RAM,
  registers and messages and loads its firmware (`firmware/amd/
  polaris10_smc.bin`, `polaris10_k_smc.bin` for kicker parts,
  `polaris10_smc_sk.bin` without the hard key) in the mode SMU_FIRMWARE
  says - protected: the boot ROM checks it - then reads its header for where
  its tables are. The engines' microcode stays loaded by this driver, so the
  SMC is not asked to load it. `gpu/polaris_power.c` (after smu7_hwmgr.c's
  smu7_enable_dpm_tasks, smu7_powertune.c, smu7_thermal.c) then does what
  Linux does: voltage control, the static screen and display gap settings,
  the voting clients, the memory arbiter moved to its F1 set; the memory's
  timings for every engine / memory level pair (the BIOS's
  DynamicMemorySettings, read back), the clock stretcher from the chip's
  fuses, AVFS's parameters (ASIC_ProfilingInfo 3.6) when fused on, stage
  2a's table uploaded, the PM fuses; VRHot, the voltage controller, ULV,
  deep sleep, DIDT (Linux's Polaris 10 register tables,
  `third_party/amdgpu/polaris10_didt.h`), DPM for the engine, memory and
  PCIe, CAC, the TDC and package power limits, the TDP target, thermal
  throttling; the thermal controller (alerts to the shutdown temperature),
  AVFS on, the fan table from the PowerPlay table's curve and the SMC's
  (fuzzy) fan control; the display gap from the mode set, and the levels it
  may use - every engine level, the memory's top one only (switching the
  memory clock under a lit screen needs the display's timing told exactly:
  stage 3). If the firmware does not start or the SMC stops answering, the
  fan goes to full speed. Left out: the UVD / VCE levels, the ACPI PCIe
  performance request. lsgpu shows the state, the clocks' current levels,
  the temperature and the fan. `tools/tests/polaris_pm.sh` runs it on a
  modelled SMC (its RAM, indirect registers, messages, boot ROM) with the
  real firmware images and checks what the SMC holds - the image, the DPM,
  arbiter and fan tables and fuses where the firmware's header puts them,
  the soft registers and registers, all 24 messages in Linux's order with
  their arguments - then protected mode, the kicker and SK images, a refused
  message, the firmware not starting, the SMC going silent, AVFS.
- **Power management, stage 3: the screen and the limits** (after Linux
  4.19's smu7_hwmgr.c state adjustment and display configuration,
  dce_v11_0.c's watermarks, the hwmon and sysfs controls). The memory clock
  switches in the screen's vblank when Linux would let it - one screen, a
  vblank of at least 190 us (GDDR5; 150 otherwise) - and when the mode was
  set here, so that its watermarks can be made for the clocks DPM uses:
  `gpu/polaris_kms.c` now programs set A for the highest engine and
  memory levels and set B for the lowest (with an RX 580's 8 memory
  channels Linux's sums give the same marks; on 2-channel boards B's is
  longer); else the memory stays at its top level. While a mode changes the
  memory is held at its top level, then the rule is applied again for the
  new one. `gpu radeon power limit W | default` sets the package power
  limit (at most the board's, as Linux), `fan-target C | default` the
  temperature the SMC's fan control aims for (from 40 C up to the video
  BIOS's), `level low | high | auto` holds the levels at their lowest or
  highest (Linux's power_dpm_force_performance_level). lsgpu shows the
  SMC's sensors - the engine and memory clocks, the load, the power drawn
  (GetCurrPkgPwr, else the PM status log), VDDC - and the limits, the
  levels, the memory clock's mode. All the SMC's users take one lock (as
  Linux's smu_lock). `tools/tests/polaris_pm.sh` and `polaris_kms.sh`
  check it on the models.
- **A compute queue and the two SDMA (copy) engines**
  (`gpu/polaris_rings.c`, after Linux 4.19's gfx_v8_0.c and sdma_v3_0.c,
  the MQD's layout from `third_party/amdgpu/vi_structs.h`; the microcode
  `firmware/amd/polaris10_mec.bin`, `polaris10_sdma.bin`, `_sdma1.bin`),
  started by `gpu radeon 3d` after the graphics ring:
  - the compute queue: the MEC's microcode loaded (MEC 1; MEC 2 runs the
    same), the doorbell aperture opened (BAR 2: a compute queue's write
    pointer goes through a doorbell), ME 1 / pipe 0 / queue 0's MQD filled
    and its registers committed through SRBM_GFX_CNTL - as Linux does for
    its KIQ (Banana OS hands no queues out, so there is no KIQ to map them);
  - the SDMA engines: AMD's golden settings, the microcode loaded halted,
    each ring's read pointer written back, its write pointer through its
    register (no doorbell), context switching on;
  - each proved with a ring test and an IB test; if one does not come up,
    the others (and the graphics ring) still run.
  Jobs are framed on each as amdgpu_ib_schedule does there (the ring's last
  job waited for, the context's TLB invalidated, the HDP flushed, the IBs, the
  HDP invalidated, the app's fence: RELEASE_MEM on the compute queue, FENCE on
  SDMA). The amdgpu
  interface offers them (HW_IP_COMPUTE ring 0, HW_IP_DMA rings 0 and 1;
  their firmware versions); each ring has its own fences, and a job on one
  ring waits for what it depends on from the others - its dependencies,
  its syncobjs, the last jobs on the buffers it names (amdgpu's implicit
  sync) - on the processor, the lock let go meanwhile.

  `tools/tests/polaris_gfx.sh` checks it on the model card: every word of
  the microcode, the queue's registers written only while it is selected,
  its doorbell; a compute job and an SDMA job in an app's space with their
  fences, an SDMA IB not 32-byte aligned refused, a syncobj from the
  compute queue waited for on SDMA, a compute job waiting (and giving up
  after 10 s) while the graphics ring is stalled on a buffer it names, then
  running once it moves. radeonsi's helper contexts run on the compute queue
  in `tools/tests/amdgpu_host`.
- **Mode setting on DCE 11.2** (`gpu/polaris_kms.c`, after Linux 4.19's
  dce_v11_0.c, atombios_crtc.c, atombios_encoders.c and atombios_dp.c; the
  newer table layouts from amdgpu's `third_party/amdgpu/atombios.h`): the
  monitor's sizes are set as on TeraScale, in the order Linux's helpers
  call the BIOS's tables - the CRTC routed to the output's DIG, power
  gating off, locked and blanked; SetPixelClock 1.7 (the BIOS works the
  PLL out: a PHY's combo PLL for DVI / HDMI, the DTO for DisplayPort), the
  timing, the scanout surface, the line buffer and the display's
  watermarks (dce_v11_0's, `third_party/amdgpu/dce_v11_0_wm.c`), no
  overscan or scaler; the CRTC on with its colour pipeline bypassed and a
  linear LUT; the DIG's stream (DIGxEncoderControl 1.5) and the
  transmitter (UNIPHYTransmitterControl 1.6, its hot-plug pin from the
  BIOS's HPD record and GPIO table).
  - DisplayPort: the AUX channel through ProcessAuxChannelTransaction
    (`rad_atom_aux`): the sink's DPCD, its EDID by I2C over AUX, the lanes
    and rate a mode needs (1.62 / 2.7 GHz, 5.4 GHz on DP 1.2 sinks), and
    link training - clock recovery, then channel equalisation (TPS3 where
    the sink has it), the voltage swing and pre-emphasis the sink asks for.
    A DP++ adaptor (the BIOS says the sink is HDMI / DVI) is driven as DVI.
  - HDMI and DVI get DVI signalling, as on TeraScale: 165 MHz (1080p60) a
    link, 330 MHz on dual-link DVI-D. Not there: HDMI's own signalling and
    audio, deep colour, spread spectrum, MST, eDP, two monitors. The display
    clock stays where the BIOS left it (no SMU power management): modes
    faster than it, or than the BIOS's pixel clock limit, are not offered.
  - lsgpu shows the mode set and, on DisplayPort, the link trained.

  `tools/tests/polaris_kms.sh` (in CI) checks it on a model RX 580's video
  BIOS (DCE 11.2's table revisions, run by the real interpreter) with a
  model DisplayPort sink behind the AUX table, 32- and 64-bit with ASan
  and UBSan: 2560x1440 on DisplayPort - the sink's EDID over AUX, 4 lanes at
  2.7 GHz, training raising the levels the sink asks for, its registers
  after it; the order of every table call and their parameters; the
  scanout, line buffer, watermarks (Linux's own figures), LUT and FMT;
  1080p on HDMI through UNIPHY1's link B; 2560x1600 on dual-link DVI-D; a
  DP++ adaptor; a sink that never recovers the clock, a link too slow, a
  mode too fast.
- **The memory controller and the GART** (`gpu/polaris_gmc.c`, after
  gmc_v8_0.c, the fields from AMD's headers in `third_party/amdgpu`):
  `gpu radeon 3d` on Polaris programs the memory controller - the video
  memory left where the BIOS put it, the system aperture over it, no AGP -
  and turns on VM context 0: a 256 MiB GART at the top of the 40-bit space
  (on a 4 GiB boundary, as amdgpu_gmc_gart_location), its one-level page
  table 512 KiB past the display's video memory, every page the dummy one
  until bound. Contexts 1-15 stay off. `tools/tests/polaris_gmc.sh` checks
  it on a model (32- and 64-bit, ASan): every register field, the table,
  the GPU's view of bound and unbound pages, and the refusals - a memory
  controller that stays busy (100 ms, not a hang), one that reads back
  nothing, no room for the table.
- **The graphics engine runs commands** (`gpu/polaris_gfx.c`, after
  Linux 4.19's gfx_v8_0.c - the direct firmware loading amdgpu offered for
  Polaris then, `amdgpu.fw_load_type=0`; 6.12 loads it through the SMU
  only): `gpu radeon 3d` stops the RLC, turns clock and power gating off,
  resets it, loads its microcode and starts it; halts the command processor
  and loads its PFP, CE and ME microcode (firmware/amd/polaris10_*.bin,
  every header checked first); starts a 64 KiB gfx ring in system memory
  through the GART with its read pointer written back, no doorbell; sends
  the clear state (clearstate_vi.h, the raster configuration, the CE's
  partitions). Then three proofs: a scratch register set from the ring, a
  fence written back at the end of the pipe (EVENT_WRITE_EOP), and an
  indirect buffer in system memory fetched through the GART whose
  WRITE_DATA lands. Any of them failing halts the engine again, stops the
  RLC and unbinds the pages, and says which (lsgpu, `gpu radeon dump`).
  The ring is handed over in blocks of 256 dwords, padded with NOPs, as
  Linux's amdgpu_ring_commit does: that is how much the CP fetches at a time.
  The register window is the whole 256 KiB BAR. `tools/tests/polaris_gfx.sh`
  checks it on a model command processor (32- and 64-bit, ASan and UBSan
  fatal): the real firmware taken word for word with its versions, the
  ring's registers, 887 context registers of clear state, every GPU address
  walked through the real GART table, the proofs - and an engine that never
  runs: refused at the first proof, halted, nothing waited on forever.
- **The apps' own address spaces** (`gpu/polaris_vm.c`, after Linux's
  gmc_v8_0.c and amdgpu_vm): `gpu radeon 3d` then sets up VM contexts 1-15 -
  64 GiB each from address 0, two levels (a 256 KiB page directory, page
  tables of 512 entries covering 2 MiB), the entries in GMC 8's format, every
  fault sent to the dummy page and reported (VM_CONTEXT1_PROTECTION_FAULT_*,
  the context and the address); idle contexts point at an empty directory.
  The directories and tables live in a 16 MiB pool of video memory past the
  GART's table. An address space takes a context while it lives; mapping
  system pages fills its tables (read-only or writable), flushes the HDP and
  that context's TLB. Jobs run in a context (`pol_gfx_submit`: the IB fetched
  and run there, the fence written back by the ring). The proof: two address
  spaces, the same address in each backed by different memory, a job in each
  writing there - each write lands in its own memory only; a third job
  writing where nothing is mapped is reported as a fault (its context and
  address) and lands nowhere. On the model (`tools/tests/polaris_gfx.sh`, its
  MMU walking the driver's own tables in model video memory): that proof,
  the contexts' registers, all fifteen at once then none, the refusals
  (unaligned, past 64 GiB, across its end), each space's mappings its own,
  and everything given back.
- **Set up for drawing** (step 5's first part, `gpu/polaris_gfx.c`
  `gpu_setup`, after gfx_v8_0.c's init_golden_registers, gpu_early_init and
  gpu_init - before the RLC and the CP start, as Linux): AMD's golden
  register settings for Polaris 10 and 11 / 12, GB_ADDR_CONFIG (its row size
  from the memory's MC_ARB_RAMCFG), the 32 tiling and 16 macro-tiling modes,
  the render backends and the raster configuration of a card with some fused
  off (an RX 570 or 580 2048SP: `write_harvested_raster_configs`), the
  compute units, each context's shader memory (SH_MEM_CONFIG / BASES: the
  apps' contexts 1-15 non-coherent, unaligned access), the SC FIFO sizes.
  Jobs are framed as Linux's amdgpu_ib_schedule: the HDP flushed, the
  context's TLB invalidated and waited for, CONTEXT_CONTROL (on a switch
  between apps' contexts the VGT flushed and the state reloaded), the IBs,
  the HDP invalidated, the app's own fence (64-bit) if it asked, the ring's
  fence; the ring is never overrun (its read pointer checked). Video memory
  the CPU cannot reach is cleared by the CP (DMA_DATA).
- **Linux's amdgpu interface on /dev/dri/card0** (`gpu/amdgpu_drm.c`,
  Linux's numbers and structures: `third_party/amdgpu/amdgpu_drm.h`, MIT,
  unchanged): what Mesa's radeonsi asks through libdrm_amdgpu, answered as
  DRM 3.27 (Linux 4.20's - the oldest radeonsi takes), with syncobjs.
  - Buffers: video memory the CPU reaches (past the display, the GART's table
    and the page tables; cleared by the CPU), video memory past that window
    for buffers the CPU never maps (cleared by the GPU; used first for them),
    or RAM (GTT). GEM_MMAP maps one into the app and returns its address
    (Linux returns an offset to mmap; Banana OS's libdrm takes the address).
    Metadata, create info, wait idle.
  - Each app its own address space (step 4's contexts, 64 GiB from 2 MiB):
    GEM_VA maps, unmaps, clears (a range taken out of a mapping, the pieces
    kept) and replaces, read-only or writable, system pages or video memory;
    refused on top of another mapping, below 2 MiB, past a buffer's end.
    Taking mappings away waits for the app's jobs first; a closed buffer's
    memory is freed only once every job the app had sent is done, whatever
    lists it gave - a job can never reach memory handed to someone else.
    Sparse (PRT) ranges are allowed and left unmapped.
  - Contexts, BO lists, CS: up to four IBs on the 3D ring in the app's
    context (preambles only on a switch), the BO list (a chunk or a list
    handle) marking what it uses, the app's own fence written by the ring
    (its buffer bound in the GART, or video memory by address), syncobjs in
    and out; dependencies are always met (one ring, in order). WAIT_CS,
    WAIT_FENCES, FENCE_TO_HANDLE (a syncobj), the syncobj requests.
  - INFO: the device (Linux's dev_info: family VI, external revision for
    radeonsi to tell Polaris 10 / 11 / 12 apart, shader engines, compute
    units and their masks, render backends, clocks, the address space, the
    memory's bus width), the IP blocks (GFX 8.0 only), firmware versions
    with feature levels, memory (VRAM_GTT, MEMORY), timestamps (the RLC's
    GPU clock counter), the registers Linux lets apps read
    (`vi_read_register`'s list: the configuration as it was set up, status
    registers live), GDS.
  - Not there: UVD / VCE, sharing buffers between
    processes (PRIME, flink), timeline syncobjs, user pointers, priorities;
    no GPU reset recovery yet. An app's fault (a job reaching outside its
    space) is counted and logged (lsgpu: "apps (amdgpu interface)").

  `tools/tests/polaris_gfx.sh` drives it as an app's libdrm would, on the
  model card (32- and 64-bit, ASan and UBSan fatal): VERSION and the syncobj
  capability, DEV_INFO and the other queries, a refused register; buffers in
  RAM, visible and invisible video memory (the GPU's fill seen), the refusals;
  an address space with five mappings and the overlapping / too low / too far
  / another app's ones refused; a job writing into RAM and video memory
  through it, a third write faulting, its fence (64-bit) and syncobj, the
  waits, the state reloaded only on a switch; CE IBs, compute, another
  context, an unaligned IB, an unknown buffer refused; a second app whose
  same address leads nowhere; a mapping cut in the middle and replaced;
  metadata; a buffer closed and gone from the space; both apps ended and
  everything back (every context on the empty directory). The drawing setup
  is checked too: Linux's table entries, golden values, a harvested RX 570
  (32 compute units, 4 render backends, the raster configuration steered
  round them).
- **Mesa's radeonsi** (`RADEONSI=1 ports/mesa/build.sh`): radeonsi, Mesa's
  amdgpu winsys and addrlib in `libOSMesa.so`, OpenGL 4.6 core.
  - Built without LLVM: every shader is compiled by ACO (`-Damd-use-llvm=false`;
    `ports/mesa/patch.py` lets Mesa 24.3 configure radeonsi without LLVM and
    libelf, whose ELF loader only LLVM's binaries need:
    `ports/mesa/banana/ac_rtld_stub.c` turns them down).
  - libdrm_amdgpu is libdrm 2.4.124's (`ports/mesa/banana/libdrm_amdgpu`,
    MIT, unchanged) linked in, with Banana OS's `libdrm_macros.h`: a buffer's
    map is the address GEM_MMAP gives. `ports/mesa/banana/drm_shim.c` gains
    the rest of libdrm it calls (the device's PCI ids from DEV_INFO, the
    syncobj requests).
  - `ports/mesa/banana/radeonsi_screen.c` opens `/dev/dri/card0` and takes
    it only if the interface is "amdgpu". Order: radeonsi, then r600, iris,
    crocus, VirGL, softpipe.
  - radeonsi's helper contexts (shader uploads, resources set up by
    compute) use the compute queue; where it did not come up they are
    graphics contexts instead (patched), whose ring runs compute dispatches
    too. (radeonsi 24.3 does not use SDMA for OpenGL.)

  `tools/tests/amdgpu_host/run.sh` (in CI) runs the Linux build of radeonsi
  on the hosted kernel interface (`gpu/amdgpu_drm.c`, the ring, the apps'
  address spaces) and the model RX 580 of `tools/tests/polaris_gfx.c`: an
  OpenGL 3.3 program (shaders through ACO, a texture, an FBO, 30 frames,
  glReadPixels) gets radeonsi's context, every job is accepted, and the
  model's command processor runs them through the app's own page tables -
  fences, CP DMA copies and fills, memory writes - with no access outside
  the app's space (the model does not draw, so the pixels are not checked).

**Next, in order** (each a milestone; each needs a `gpu radeon dump` from a
real card first):

1. ~~Mode setting on DCE 11.2~~ (done, above - not yet run on a card).
   Later: HDMI signalling above 165 MHz (and its audio), the display clock
   raised for faster modes.
2. ~~The memory controller and the GART~~ (done, above - not yet run on a
   card; the memory controller's microcode is loaded by the video BIOS on
   these boards, to be checked on one).
3. ~~The graphics engine starts and runs commands~~ (done, above - not yet
   run on a card), with the drawing setup (golden registers, tiling tables,
   render backends), a compute queue and the SDMA engines. Clocks stay
   where the BIOS left them (no SMU power management yet: slower, but
   working).
4. ~~Per-process GPU address spaces~~ (done, above - not yet run on a card).
   Contexts are kept by an address space while it lives (15 at most at
   once); sharing them out per job as amdgpu does is a later refinement.
5. ~~Linux's amdgpu interface on /dev/dri/card0~~ (done, above - not yet
   run on a card). Later: buffers moved between video memory and RAM under
   pressure (they stay where they were made), GPU hang recovery.
6. ~~Mesa's radeonsi~~ (done, above - run on the model card only).
7. ~~The compute queue and the SDMA engines~~ (done, above - not yet run on
   a card). Later: more compute queues (a KIQ handing them out), SDMA's
   RLC queues, interrupts instead of polling.
8. **Power management** (the clocks raised from where the BIOS left them),
   after Linux 4.19's powerplay (smu7_hwmgr.c, polaris10_smumgr.c, about
   15,000 lines), in stages - because once the driver loads the SMC's
   firmware, the fan and the thermal limits are the tables it gives it:
   - ~~stage 1: the PowerPlay table read~~ (done, above: read only);
   - ~~stage 2a: the SMC's DPM table built~~ (done, above: not sent) - the
     clock levels' voltages (EVV for leakage IDs), the engine PLL's
     settings, the PCIe, ACPI, boot and ULV levels, BAPM's limits;
   - ~~stage 2b: the SMC's firmware loaded and DPM started~~ (done, above:
     `gpu radeon power on`, off by default) - the memory's timings, the
     fuses, the clock stretcher, AVFS, DIDT, the power limits, the fan and
     the thermal controller; the memory kept at its top level;
   - ~~stage 3: the display's needs told to the SMC~~ (done, above: the
     memory clock switched in vblank, both watermark sets; the power limit,
     the fan's target, the levels settable; the sensors shown);
   - later: DPM on at start once it has run on a card, the UVD / VCE
     levels (with a video decoder), more than one screen.

## Java and LWJGL

Minecraft's F3 screen names the processor ("CPU: 8x Intel(R) Core(TM) ...")
through the OSHI library, which reads `/proc/cpuinfo` and
`/sys/devices/system/cpu` (written by Banana OS at every start) and, in
OSHI 6 (Minecraft 1.19+), uses JNA: its own Linux `libjnidispatch.so`
loads on Banana OS (the SDK's `dlopen` gives it the app's C library).
Run Java with `-Dos.name=Linux`, as LWJGL needs anyway.

`java.bpk` carries the Mesa runtime's `libOSMesa.so` in `/usr/java/lib`
(CI copies it from the `mesa` job), so Java apps that draw through LWJGL,
such as Minecraft, use the same drivers as the Mesa ISO.
Mesa tries radeonsi (a Radeon RX 400 / 500 with `gpu experimental on`), then
r600 (a Radeon HD 5450 - 7450, the same), then Iris, then Crocus, then VirGL,
then softpipe. On a 2nd
generation Core (Sandy Bridge, gen6) Crocus gives OpenGL 3.3 core and
compatibility, enough for Minecraft 1.7 to 1.20. If the Mesa runtime is also installed,
`/lib/libOSMesa.so` is found first; it is the same build.

On a GPU, a window's frames are shown a frame behind (`sdk/lib/gl3.c` with
Banana's OSMesa, `OSMesaBananaSnapshot(2)`): at each flush the GPU blits the
frame into one of two staging textures and the one before is copied to the
app, so the processor and the GPU work at the same time. (Not through
`glReadPixels` into a pixel buffer: r600 does that on the processor.)
`BGL3_SYNC=1` copies each frame at the swap as before (the processor waiting
for the GPU).

Like every OpenGL app, Java uses a supported GPU by default (`gpu3d off`
switches it off). Start Java again after switching. Run `glinfo` to see the renderer
that apps will get. Minecraft also reports it in its log and F3 screen. Each
frame is drawn on the GPU and copied back into the window, so the copy costs
some speed at high resolutions.

## Mesa ISO in prereleases

Each prerelease ships bootable BIOS/UEFI images: `Banana_OS.iso` (standard,
64-bit), `Banana_OS-32.iso` (32-bit, no Mesa), `Banana_OS-mesa.iso` (the same OS
plus the 64-bit Mesa runtime) and, when its build is done, `Banana_OS-full.iso`
(Mesa, every port and Java).
The Mesa image installs `/apps/mesa/libOSMesa.so` and the `glinfo` CLI command.
It adds no desktop or Start-menu launcher. OpenGL/EGL apps prefer this runtime
over Java's bundled copy (the same build). The package owns a /lib/libOSMesa.so
symlink, so existing applications work without recompilation; removal clears
that link only while it still points to this package. The runtime persists across installation
and updates like other built-in packages; it can be inspected in the package manager.

Both Intel Mesa drivers are included: Crocus for 1st–4th generation Core
(Ironlake through Haswell), Iris for 5th–10th generation (Broadwell through
Comet Lake and Ice Lake), including supported desktop and laptop PCI IDs.
Core processor generations differ from GPU generations (gen5 through gen11).
VirGL and softpipe remain available for virtual machines and software fallback.
The 32-bit kernel does not gain Mesa.
CI tests the Mesa profile with 1 GiB RAM (the standard ISO with 512 MiB).
At 512 MiB an installed Mesa system can exhaust memory when starting LibJS
after OpenGL use; allocate at least 1 GiB for this combined profile and more
for demanding pages.

Intel acceleration is experimental. Crocus has run on a real Sandy Bridge desktop
(HD Graphics 2000: Minecraft 1.20.4 through Java); the other generations are
tested against register/command-streamer models only. On hardware, inspect
`lsgpu` and run `gpu3d test`; apps use the GPU unless `gpu3d off` was given. Start a new GL app or run `glinfo` to see
the actual renderer. `gpu3d off` restores software rendering and is saved.
Unsupported hardware keeps the firmware display and software renderer;
this image does not add Vulkan or hardware video decoding.

Build the same variant locally:

```sh
CROCUS=1 IRIS=1 JOBS=2 sh ports/mesa/build.sh
make -C ports/mesa/runtime mesa-x86_64.bpk
make MESA_BPK="$PWD/ports/mesa/runtime/mesa-x86_64.bpk"
mv Banana_OS.iso Banana_OS-mesa.iso
```

Supply `LIBJS_WORKER_BPK=...` as usual when reusing a prebuilt LibJS renderer.
Omit `MESA_BPK` to return to the standard variant; the generated package list
is refreshed in both directions. CI compiles Mesa with Debian 13 and LLVM 17
(only the build-time Intel shader compiler uses LLVM). It checks both Intel
driver models, live ISO boot and software fallback, then BIOS/UEFI upgrades
from builds 212 and 218 and the installed runtime after reboot. Both ISOs
are published only after the boot/upgrade matrix passes.

## WebGL in the browser

A page's WebGL context runs in a GPU worker of its own (`apps/webgl`): the
page's isolated renderer records the calls (`web/webgl.c`, the stream in
`web/webgl_ops.h`) and the kernel's broker (`web/remote_page.c`, `WW_GL`)
hands them over; the worker plays them with OpenGL ES 2.0 through the SDK's
EGL (an off-screen pbuffer) and reads each shown frame back. The worker is a
web worker with a second restriction level (`kernel/app.c`,
`app_spawn_gpu_worker`): besides the web workers' calls it may open files
read-only, only those whose own path is in Mesa's folders or `/dev/dri/`,
and use the GPU calls (`gpu_call`, `drm_ioctl`, threads). The GPU objects it
makes are its own, as for any app. A page gets up to eight contexts; they
end with the page or when the worker fails (the context is then lost).

`getContext('webgl2')` asks the worker for OpenGL ES 3.0 (`WW_GL_INIT`'s
third argument; the worker answers the version it could make, and a page
gets no WebGL 2 context where Mesa has no ES 3.0). WebGL 2's calls are more
commands of the same stream: vertex arrays, 3D and array textures, immutable
storage, multiple draw buffers, `blitFramebuffer`, multisampled
renderbuffers, uniform buffers and blocks, unsigned and non-square
uniforms, integer attributes, `clearBuffer*`, samplers, queries, transform
feedback, buffer copies and `getBufferSubData`, instanced and range draws.
Sync objects are signalled at once (the stream runs in order).

A frame comes back through the kernel as RGBA: the answer buffer is sized
for the frame (`WW_GL_REPLY`), and a drawing buffer is at most `WW_GL_PIXELS`
(4 Mi pixels, 16 MiB a frame; a larger canvas gets a smaller buffer of the
same shape, as WebGL allows). The GPU worker looks for the next command every
millisecond for a second after each one (the kernel no longer sleeps 10 ms in
its wait), and the page's worker waits 1 ms between looks at a frame's
answer, so an animation is not held back by polling.


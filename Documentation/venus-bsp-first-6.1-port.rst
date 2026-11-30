Xiaomi Mi 11 (venus) SM8350 BSP-first Linux 5.4 to ACK 6.1 upgrade
===================================================================

**STATUS (2026-11-24): FULL BSP-FIRST HOST BUILD PASSES; PHONE BOOT UNVALIDATED.**

This worktree is a child of the *original vendor 5.4.302 main branch*
(commit 412a1fcc1); it is NOT based on a new ACK 6.1 driver tree.
Original 5.4 vendor drivers remain the target of the port. Android ACK
6.1.176 (tag android14-6.1-2026-09_r1) supplies the Linux kernel core.
The old 5.4 tree and earlier ACK6.1-first experiment remain untouched.

Imported ACK 6.1 core, keeping original Qualcomm BSP
-----------------------------------------------------

The new core replaces upstream files in arch, block, init, fs, io_uring,
include, ipc, kernel, lib, mm, net, scripts, security, crypto, virt, usr,
certs and build tools, plus top-level Kbuild, Kconfig and Makefile.
The original downstream *drivers*, *techpack*, and *sound* are NOT
wholesale replaced by upstream ACK6.1 drivers. Where a generic driver
file is incompatible, it is separately updated and documented.
The original driver sources have NOT been verified against the new
core APIs and will require a considerable real porting effort.

Debug and recovery
------------------

The original origin/debug commit 52e126706 was integrated into this
5.4 branch as d7a7a61d6 before importing the ACK6.1 core. The
6.1-compatible equivalent logger (8192-stage/initcall events and
bounded dual-slot /metadata printk capture) was then carried over.
It is enabled in ``arch/arm64/configs/venus_bsp61_defconfig``.
It does not persist logs on panics before /metadata is mounted.
A known valid SRAM/ramoops/early UART facility is still necessary.

Important source and Kconfig adjustments
----------------------------------------

* ACK6.1 Kconfig lexer accepts old vendor ``---help---`` keyword while
  leaving all vendor Kconfig files intact except the documented USB
  gadget nested-choice restructuring required by the 6.1 parser.
* Original SukiSU Ultra ``KernelSU`` git submodule is checked out at
  b34a3c98b027c21e1e12aee21122b9115657296e, matching the 5.4 BSP.
* Obsolete old-only cpucaps.h in arm64/include/asm and two old-only UAPI
  headers that collided with the 6.1 generated headers were removed from
  the new worktree; the files remain retrievable from Git parent.
* Generic ``drivers/irqchip/irqchip.c`` was updated from ACK6.1 for the
  changed section syntax and new upstream platform IRQ helper.
* The non-venus-specific upstream generic ``irq-gic.c`` (GICv2) is
  updated for the changed ARM64 IRQ core API; the original downstream
  GICv3/Qualcomm-specific controllers are preserved pending manual port.
* All other old QCOM/downstream drivers still need API compatibility
  checks, particularly SCM/SMEM/GCC/RPMh, UFS inline encryption, KGSL,
  WCNSS, display, audio, camera, F2FS, SMMU/TBU and USB.

Build validation
----------------

``gki_defconfig`` successfully generates a 6.1 configuration, but the
first compile attempts encountered missing io_uring/resolve_btfids,
obsolete old ARM64 headers, and generic irqchip API errors. Those
particular file-level blockers were addressed; full GKI build and
original Venus hardware configuration are not yet proven to compile.

The original Venus configuration has been retained as
``venus_defconfig``. A 6.1-specific debug variant is provided as
``venus_bsp61_defconfig``. Enabling a Kconfig symbol is not proof the
old driver can compile, let alone operate with its existing ABI.

``build_venus_bsp61.sh`` makes ONLY ``Image.gz`` after config + source
integration succeeds. It does NOT create boot.img, modify vbmeta, or
flash any device partitions.

The old original ``build_venus.sh`` targets 5.4 and must not be used
for ACK6.1 until its internal version/config assumptions are ported.

Release gate
------------

Do NOT use this kernel on a real device until it compiles with the
needed vendor features, the unchanged vendor_boot/dtbo/module ABI has
been validated, and an original backup/recovery path exists.
No current Image.gz should be represented as a bootable Venus 6.1.

Initial compiled failures actually observed
--------------------------------------------

The upstream GKI defconfig parses successfully with a compatibility
lexer; the vendor debug config also parses successfully but cannot yet
satisfy all original 5.4 Kconfig selections (KGSL/SCM/UFS dependencies
need review). The Kbuild test progressed to 6.1 ARM64, KVM, scheduler,
block, MM, FS and driver objects, but did **not** produce Image.gz.
Observed errors included missing ``io_uring/io-wq.h`` (imported), obsolete
``arch/arm64/include/asm/cpucaps.h`` shadowing 6.1 generated definitions
(removed in this worktree), generic ``irqchip.c`` section syntax
(updated), and 5.4 ``irq-gic.c`` references to removed IRQ helpers
(updated to the 6.1 generic file). The next integration steps are
upstream driver core API alignment and vendor Kconfig/dependency fixes,
then a full build with the original 5.4 vendor feature set.

Vendor Kconfig recovery after initial core import
-------------------------------------------------

The vendor 5.4 build auto-selected ``ARCH_QCOM`` and ``ARCH_LAHAINA`` via
its old platform Kconfig chain. ACK6.1 no longer selects the latter and
the former was missing from the old minimal ``venus_defconfig``.
The BSP-first defconfig now explicitly enables both. The original
``drivers/firmware/Kconfig`` is additionally sourced from the preserved
old ``drivers/Kconfig`` (ACK6.1 used to source firmware Kconfig there),
which restores visibility of ``QCOM_SCM`` and ``HAVE_ARM_SMCCC``.
Kconfig-generation checks confirmed the following are set to y:

* ``ARCH_QCOM`` and ``ARCH_LAHAINA``
* ``QCOM_SCM`` and ``QCOM_QFPROM``
* ``QCOM_KGSL``, ``PINCTRL_LAHAINA`` and ``SCSI_UFS_QCOM``
* ``QCA_CLD_WLAN`` and ``VENUS_BOOTTRACE``

These flags show that old feature *configuration* is restored. They do
not prove the original driver source compiles against the new 6.1 API.

Partial audio and generic interrupt ABI shims
---------------------------------------------

The first full Venus/GKI source compile after importing ACK6.1 failed
in 5.4 generic IRQ code and downstream ALSA. Generic upstream 6.1
``irqchip.c``, GICv2 ``irq-gic.c`` and GICv2 MSI ``irq-gic-v2m.c``
were imported from the ACK reference while keeping the existing
Qualcomm/Lahaina-specific irqchip sources unchanged.

The original 5.4 Qualcomm ``sound/core/init.c`` depends on soundcard
``offline``, ``offline_change`` and ``offline_poll_wait`` fields and the
old two-argument ``snd_power_wait(card, state)`` interface. A bounded
compatibility change restores these declarations in 6.1 ``include/sound/core.h``
without replacing the vendor sound sources. Host compilation of
``sound/core/init.o`` succeeded. This is **not yet a complete ALSA port**.

Additional targeted compilation found 5.4 ``sound/core/control.c`` relies
on removed ``snd_card.user_ctl_count`` and UAPI
``snd_ctl_elem_info.dimen``; ``pcm_native.c`` relies on old DMA types
and runtime helpers. Those require actual compatibility-port decisions,
not blanket suppression of compiler errors or unsafe ABI stubs.

The Debug branch logger has been checked in the NEW BSP-first tree:
``kernel/venus_boottrace.o`` compiles successfully with the 6.1 core.
The generic GICv2 MSI ``irq-gic-v2m.o`` also passes compilation.

A complete 6.1 ``Image.gz`` has NOT yet been produced from the BSP-first
source. The earlier separately built ACK6.1-first ``Image.gz`` artifacts
belong to the *opposite* experimental approach and are not the output
of this corrected BSP-first migration.

ALSA, IRQ, MHI and GPIO API migration — next development stage
--------------------------------------------------------------

**This is a source/compile milestone only; the BSP-first kernel still does
not produce a complete Image.gz or boot on hardware.**

ALSA generic core:

* Migrated 6.1 control, control_compat, PCM native, pcm_compat, pcm_local,
  timer, timer_compat, hrtimer, vmaster, device, hwdep_compat, pcm_memory,
  pcm_misc and other generic ALSA internals as needed while keeping
  downstream sound/soc and techpack/audio intact.
* Restored Qualcomm-specific `snd_pcm_ops.compat_ioctl` support and real
  forwarding for `'C'` and `'U'`-type 32-bit PCM private ioctls from
  the 6.1 compatibility layer to the vendor driver callback.
* Preserved the original 5.4 online/offline `snd_card` extensions and
  two-argument `snd_power_wait` ABI. Preserved `CONFIG_AUDIO_QGKI`
  substream runtime lock, hostless buffer flag and zero-period-jiffies
  XRUN guard for the original Qualcomm sound/soc clients.
* Ported original Qualcomm card state reporting in /proc to modern
  `pde_data` and `struct proc_ops` rather than discarding that function.
* Original Qualcomm USB-Audio QMI client calls the 5.4-only
  `snd_usb_enable_audio_stream`; its 5.4 `sound/usb/pcm.c` MUST be kept
  until the function is deliberately ported. No blind upstream replacement.

Qualcomm bus and interrupt routing:

* Migrated generic GICv3 / GIC ITS / GICv4 core to ACK6.1 interrupt APIs.
  Kept downstream IRQ event records via `uncached_logk`, abnormal wake
  records, and a bounded GIC distributor pending-IRQ resume scan. These
  modifications compiled in standalone units but were not boot-tested.
* Restored the original Qualcomm MHI public `include/linux/mhi.h` ABI to
  match the retained 5.4 MHI driver. The 6.1 generic header uses an
  incompatible MHI transport model. Migrated the five original MHI core
  objects to new random, DMA and printk APIs; unit compilation passed.
* Qualcomm MHI rings previously used removed
  `DMA_ATTR_FORCE_NON_COHERENT`. Because their accesses lack explicit
  CPU/device sync calls, the adapted allocation/free paths use 6.1
  coherent DMA allocation rather than noncoherent allocation without
  synchronization. **The DMA memory/cache behavior requires testing**.

GPIO, SPMI and related common driver infrastructure:

* Updated the generic 6.1 GPIO framework `gpiolib` and companion header,
  OF, sysfs, devres and character-device implementation, preserving
  all original GPIO chip hardware drivers and Kconfig choices. The old
  standalone `gpiolib-devprop` object is no longer linked because its
  function is now internal to upstream 6.1 gpiolib.
* Enabled the original GPIO character ABI and its V1 compatibility via
  CONFIG_GPIO_CDEV=y / GPIO_CDEV_V1=y. Original Venus config has
  CONFIG_GPIO_SYSFS=n, so sysfs registration is not built or required.
* Migrated original Qualcomm SPMI parent GPIO IRQ four-cell firmware spec
  via the 6.1 `populate_parent_alloc_arg` API without changing the
  Qualcomm pin data and USID mapping. Its object compiled successfully.
* Updated generic PWM framework / sysfs, generic PHY core and selected
  generic pinctrl and legacy audio objects to 6.1 APIs; maintained old
  downstream device-specific chip drivers to be ported separately.

Major remaining blockers observed in a REAL full build:

* Original Qualcomm QTI PWM LPG chip driver `drivers/pwm/pwm-qti-lpg.c`
  expects `pwm_state.output_type`, `PWM_OUTPUT_MODULATED` and
  `pwm_ops.get_output_type_supported`, which ACK6.1 removed. Cannot
  be made safe by simply deleting those fields: the modulation/LED
  behavior needs an explicit API redesign and hardware validation.
* Old PCIe driver core / host controller depends on pre-6.1 PCI APIs;
  original Qualcomm PHY, inline crypto, SMMU/IOMMU and vendor module
  integration have not been ported or validated.
* Original `sound/usb/pcm.c`, `sound/usb/stream.c`, `sound/usb/midi.c`
  and the 5.4-only `include/linux/dma-noncoherent.h` need appropriate
  API adaptation while preserving their original USB Audio/QMI/IPA
  device behavior, not just global removal.
* Many remaining out-of-tree drivers are untested. No guarantee of
  Android 17 bootability or unchanged vendor_boot 5.4 module compatibility.

Selected actual compiler logs on Ubuntu1:

* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-alsa-target-v3.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-gicv3-qcom-trace-v2.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-mhi-full-basic-units.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-pmic-spmi-gpio-irq-compat.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-gpio-gpiolib-units.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-final-gpio-pwm-alsa-mhi-regression.log`

The new source branch does not create `boot.img` or change device
partitions. Only build an Image.gz after all full compilation errors
have been resolved. Do not reuse the older *opposite-direction* ACK6.1
Image.gz artifacts as a BSP-first image.

QTI LPG, PCIe, ASoC and clock porting — subsequent development stage
-------------------------------------------------------------------

**Source/API compilation work only. No complete BSP-first Image.gz has yet
been generated.** All work below is on `port/venus-6.1-bsp-first` only.

* Qualcomm LPG PWM and tri-color LED: restored original
  `PWM_OUTPUT_FIXED` and LUT-based `PWM_OUTPUT_MODULATED` output state and
  availability callback in the ACK 6.1 framework. The generic PWM core
  validates supported mode requests and detects output-type changes;
  QTI LPG and tri-LED original hardware drivers remain intact.
  All three object units built; hardware ramp/breathing has not been tested.
* Qualcomm PCIe: ACK6.1 generic PCI device enumeration, port service,
  endpoint and host resource core; QTI `pci-msm` and dedicated MSI domain
  implementation preserved and adapted. Original QTI PCI L1SS config save
  and restore was carried over to the ACK6.1 generic PCI core and ASPM;
  its save buffer allocation is preserved. Original QTI device-tree
  children matching coexists with the ACK6.1 standard matching API.
* Qualcomm MSI: `.msi_finish` was removed by 6.1. Original PCI MSI client
  DMA doorbell mapping is now created after a successful parent IRQ domain
  allocation slot check, and unmapped on existing final free. The
  resulting device and domain code compiled; IOMMU/MSI hardware behavior
  remains **unverified**.
* Qualcomm USB Audio/QMI: original USB audio QMI service, PCM mmap SG page
  accessor, MIDI interface and USB stream all compile with 6.1 APIs.
  The original QMI control interface was **not** removed.
* Critical CLK Kconfig: restored missing `config HAVE_CLK` definition in
  downstream 5.4 Kconfig; `olddefconfig` now results in HAVE_CLK=y, fixing
  6.1 common clock kernel stubs vs exported function redefinitions.
  Migrated the CLK generic core / clkdev / divider, preserving QTI
  `CLK_IS_MEASURE` clock-parent programming semantics, and adapted all
  ten void-returning vendor PLL registration `.init` callbacks to the
  ACK6.1 int-returning callback without changing their register setups.
  General CLK and Qualcomm alpha PLL objects compile.
* ALSA / ASoC: retained vendor 5.4 ASoC structs and headers (rather than
  forcing incompatible 6.1 ASoC definitions on the 5.4 vendor drivers).
  Retained the original Qualcomm card online/offline, PCM delay callback,
  frontend/backend compressed stream reference, and private compressed
  gapless next-track ioctl 0x80. Generic 6.1 raw MIDI, memory alloc, and
  DMAEngine support adapted to the original vendor interface. ASoC core,
  PCM, compressed backend, rawmidi and generic ASoC DMAEngine units compile.
  Further topology and DSP/Bluetooth/audio device testing is required.
* ACK6.1 generic backlight, AMBA, HDMI, PHY and selected PCI & DMA
  helpers are now used, preserving downstream Qualcomm device-level
  sources separately.

Current Image.gz full build still stops at compile stage. Confirmed
remaining incompatible files in recent build include:

* `drivers/pci/controller/dwc/pcie-designware-ep.c` — original 5.4 EP
  callback signatures vs ACK6.1 PCI EPC virtual-function signatures.
* `drivers/video/backlight/generic_bl.c` — obsolete generic backlight
  class device APIs, not available in upstream ACK6.1 as the same source.
* `sound/soc/soc-topology.c` — old ASoC UAPI `bclk_master` and
  `fsync_master` vs new 6.1 role fields; do not blindly reassign values
  or change the Android userspace topology ABI.
* Other vendor drivers not yet compiled, and old downstream
  `include/linux/dma-noncoherent.h` / SMMU/ION DMA cache handling.

Do not disable actual Qualcomm hardware functionality merely to get
Image.gz to compile. `CONFIG_VENUS_BOOTTRACE=y` remains enabled; there is
no complete Image.gz, no boot.img generated, and **no phone was flashed**.

Ubuntu1 build logs:

* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-qti-lpg-and-tri-led-v2.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-qcom-msm-msi-domain6.1.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-usb-midi-sg-4-targets-pass.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-clk-have_clk-config-rebuild.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-qcom-alpha-pll-new-init-signature.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-qcom-asoc-core-pcm-delay-blocks.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-before-commit-final-image-build.log`

Stage 4: original QTI PCI Endpoint, backlight, ASoC, RPMh and QMI port
---------------------------------------------------------------------

Status: **In-progress source/API port; Image.gz does not yet link or build.**
This stage keeps the original 5.4 Qualcomm BSP drivers, and does not change
any device partitions. The experimental source remains on
``port/venus-6.1-bsp-first``. The original 5.4 repo remains untouched.

* **PCI Endpoint / MSI**: Qualcomm DesignWare EP provider is still the
  original source. ACK 6.1 `pci_epc_ops` calls now have `func_no` and
  `vfunc_no` parameters; the downstream implementation supports PF 0 only
  and now explicitly rejects unsupported functions instead of mistakenly
  writing PF 0 registers. The original MSI and MSI-X handlers, BAR window,
  MSI-X TABLE/PBA programming and endpoint memory allocator have been
  adapted. Relevant endpoint object builds.
* **PCI generic MSI subsystem**: ACK 6.1 no longer builds the old single
  `drivers/pci/msi.o`; the source tree now contains the genuine upstream
  `drivers/pci/msi/` core (including `msi.c`, `pcidev_msi.c` and
  `irqdomain.c`) with corresponding Makefile wiring. The Qualcomm MSM MSI
  IRQ-domain provider and `PCI_MSI_IRQ_DOMAIN=y` remain in use. The unused
  legacy compatibility object is not configured on the current arm64
  target. No hardware PCI/MSI test performed.
* **PCI core/power**: ACK 6.1 generic sysfs, probes, VPD, access, bus,
  resource allocator, PCI ECAM, PCI IRQ, slot and quirks were rebuilt.
  Original Qualcomm `no_d3hot` device power restriction was carried into
  6.1 PCI device and driver PM logic. QCOM PCI L1SS save/restore remains
  retained from the preceding stage. **Binary KMI compatibility of the
  changed PCI device layout with any immutable vendor modules is unknown.**
* **Backlight**: the legacy `generic_bl_info` platform-data structure was
  retained in `generic_bl.c` rather than disabling the original generic
  brightness driver. Qualcomm WLED uses ACK 6.1 LED trigger `spinlock_t`
  locking with saved IRQ flags; original flash/backlight paths stay.
  Hardware dimming and flash must still be tested.
* **ALSA topology**: original topology keeps BCLK and FSYNC controller
  interpretation; new ACK 6.1 `bclk_provider` and `fsync_provider` fields
  occupy the same byte offsets and numeric value space as legacy master
  fields. The `fallthrough;` annotations were migrated without changing
  link format policy. The object builds; userspace ABI still needs tests.
* **Qualcomm peripheral DMA and network**: Qualcomm GPI OF-xlate explicitly
  acquires the exact DMA channel using the still-existing 6.1
  `dma_get_slave_channel()` implementation, with corrected type widths and
  MMIO mapping. ICNSS2 (WLAN power, QMI messages and main) and original
  QRTR/MHI packet-list/fatal-reset handling were updated to the new QRTR
  endpoint and MHI channel APIs. Their objects build, but DMA/WLAN/MHI
  runtime behavior has not been verified.
* **QCOM SCM / MDT / PIL**: kept actual original 5.4 SCM/PAS and MDT
  public ABI declarations because existing in-tree Qualcomm SCM,
  peripheral-loader and MDT implementations use the original signatures,
  not the selected generic 6.1 header's newer PAS metadata API. Original
  `qcom_scm_pas_init_image()` retains its 3-argument contract and in-call
  DMA metadata cleanup. Ramdump's removed ELF string-table accessor is
  now a local helper that preserves the original ELF header format.
  Key objects compile; signed firmware authentication and loading have
  not been boot-tested. Review consumers of the generic 6.1 SCM API.
* **RPMh clock provider DT ABI**: the original 5.4 downstream RPMh
  clock numbering was changed in 6.1's public DT bindings. The
  original Qualcomm `clk-rpmh.c` provider includes a **separate local**
  copy of the old clock ID values so it remains compatible with the
  immutable vendor device tree. The 6.1 global binding header is
  unchanged. **Do not replace that private header with the global
  6.1 header; IDs collide and would silently drive wrong clocks.**
  6.1 in-tree DTS clock numbering should be checked before building any
  non-original DTB and the boot DTB source must be audited separately.
* **RPMh / CMD-DB and QMI**: original Qualcomm RPMh/CMD-DB header and
  implementations now agree on `rpmh_invalidate()` return value and
  standalone status helper. Original QMI encode/decoding, transport and
  transaction logic was retained, with element descriptors made immutable
  (`const`) to satisfy the ACK 6.1 public API without disabling or
  replacing the transport. All targeted objects compile.
* **Other generic 6.1 ports**: VirtIO core and ring, Common CLK mux/gate/
  fixed/gpio, Qualcomm PLL/RCG2/branch/HFPLL/GDSC/regmap-divider,
  serializable panic notifier registration, PCI X-Gene, ACPI stubs,
  TTY-adjacent helpers and ramdump/boot/sleep stats have been progressed
  and targeted objects compiled as reported by the per-object logs.

**Last full-build result:** still compilation failure, no `Image.gz`.
The subsequent blockers are primarily `drivers/regulator/core.c` and
`helpers.c`, generic `drivers/tty/serial/serial_core.c` and hvc/8250,
`drivers/reset/reset-scmi.c`, original Qualcomm `socinfo.c`,
`qcom_ipcc.c`, and `qcom_rimps.c`. These are not treated as optional
hardware features. Do not disable regulator, UART, SCMI or IPCC to obtain
an image; migrate their real public APIs and restore Qualcomm behavior.
Linking, KMI checks, DT compatibility and phone boot remain unverified.

Current stage logs:

* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage4-pcie-dwc-endpoint-objects-v4.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage4-backlight-topology-object.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage4-gpi-dma-icnss2-migration.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage4-qti-qrtr-mhi-legacy-compat.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage4-venus-mdt-loader-legacy-header.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage4-original-QMI-6.1-const-contract.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage4-venus-legacy-rpmh-clock-ids.log`
* `/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage4-tenth-full-Image.gz.log`

`CONFIG_VENUS_BOOTTRACE=y` retained. No boot.img was generated or flashed.

Stage 5: ACK 6.1 regulator, serial/TTY and Qualcomm SOC adaptation
-------------------------------------------------------------------

**Source progress only. This is NOT a finished or boot-tested kernel.**
Started from stage 4 commit ``f3578755f``. All changes apply to the
experimental ``port/venus-6.1-bsp-first`` branch; the original 5.4 tree and
separate ACK 6.1 reference tree are unchanged. Device partitions untouched.
Only ``Image.gz`` was requested as a build artifact, and none exists yet.

* **Regulator core:** generic 5.4 core/helpers/dummy/devres/internal API was
  replaced with ACK 6.1 generic framework. Qualcomm PM8008 depends on the
  previously exported ``regulator_lock()`` and ``regulator_unlock()`` to
  protect OCP notifications; these use the *actual* existing ACK 6.1
  regulator recursive lock, made non-static and exported GPL. Original
  PM8008 OCP notifications remain, as do LCDB drivers. The Qualcomm 5.4
  ``CONFIG_REGULATOR_QTI_DEBUG`` extra debugfs code has **not** been ported
  to the ACK generic core (it is not enabled in this build config). Do not
  mistake that for verified original vendor-debug feature parity.
* **TTY and consoles:** replaced the genuinely generic 5.4 TTY core,
  ldisc, n_tty, tty ioctl, tty port, serial core, earlycon, HVC and 8250
  sources with ACK 6.1 versions and adapted termios infrastructure.
  Original Qualcomm MSM GENI UART and MSM vendor Kbuild entries remain.
  Original GENI IRQ bit masks ``GENMASK(5,6)`` and ``GENMASK(7,8)`` were
  corrected to ``GENMASK(6,5)`` and ``GENMASK(8,7)`` to match checked 6.1
  mask semantics; original vendor TIOCPMGET/TIOCPMPUT/TIOCPMACT ioctl IDs
  ``0x544D``, ``0x544E``, ``0x544F`` were explicitly preserved. The real
  Qualcomm GENI UART target builds; no serial runtime test has happened.
* **SCMI Reset:** adopted full upstream ACK 6.1 reset protocol ops via
  ``devm_protocol_get`` rather than the removed direct handle field.
  **Qualcomm socinfo:** retained original cascading sysfs fields with
  12 explicit fallthrough annotations. **Qualcomm IPCC/RIMPS:** replaced
  removed ``readl_no_log``/``writel_no_log`` with ordered ``readl`` and
  ``writel``, preserving mailbox signals, register offsets, and IRQ paths.
* **Qualcomm LLCC and EDAC:** restored the *original* vendor LLCC public
  struct layout / usecase numbers for existing original cache-slice,
  EDAC and downstream clients. Both LLCC and EDAC objects compile.
  This layout differs from generic ACK 6.1 and needs KMI and DTB auditing.
* **Qualcomm Minidump:** locally restored the original ELF section,
  program header and string-table traversal, without removing the
  original dump collector; ``msm_minidump.o`` compiles. Kmsg boottrace
  remains configured independently.
* **Gunyah/Haven mem-buf:** original downstream dma-buf implementation
  already provides **synchronous** ``dma_buf_put_sync``, critical for
  allocation ordering; this symbol was declared again for mem-buf in
  ACK 6.1 ``dma-buf.h``, not replaced by asynchronous ``dma_buf_put``.
  Stage-1 memory hotplug paths now use ``mhp_params`` with
  ``pgprot_mhp(PAGE_KERNEL)``, ``MEMBLOCK_NONE`` and new
  ``arch_remove_memory`` signature. Address-width and PTR_ERR printf
  formats were corrected, preserving stage-2 VM ownership/transfer code.
  All changes are compile-only; memory ownership and hot-unplug must
  **not** be run on a device until audited and tested.
* **Other verified objects:** generic 6.1 PL011, Samsung TTY, SPRD, 8250
  FSL/PCI/early console, and original Qualcomm MSM RNG using
  ``kfree_sensitive`` to preserve clear-before-free semantics.

**Full-build diagnostic (not a bootable image).** The final ordinary
``make Image.gz`` failed on original generic IOMMU API/structures, Qualcomm
``drivers/gpu/msm`` KGSL, generic DRM/TTM, Qualcomm ``mem-offline`` and
other subsystems; see the logs. A ``make -k Image.gz`` diagnostic exited
with code 2, and logged **5215 compiler error lines**. The parsed report
contains **607 distinct relative file paths** (many errors are transitive
or repeated, and some TTY errors were fixed after that diagnostic began).
This cannot be equated to 607 independently confirmed bugs.

**Critical next-stage blocker: Qualcomm ``mem-offline.c``:** the old 5.4
implementation directly manipulates ARM64 PUD/PMD/PTE mappings and calls
internal ``set_memory_valid``, old ``create_pgtable_mapping``, private
compaction helpers and LRU migration functions. Linux 6.1 changed the
P4D and direct-map lifecycle. In particular, new
``create_pgd_mapping`` is **__init**, and must not be called at runtime.
The old ``bootloader_memory_limit`` origin no longer exists in ACK 6.1;
**do not replace it with** ``memblock_end_of_DRAM`` or any guessed limit.
A correct rewrite must identify the original reserved/offline memory
layout from actual bootloader/DT data, and use supported memory-hotplug
APIs with migration success/failure handling. The unchanged vendor DTBO
cannot be relied upon to provide new 6.1 bindings. Do not stub this
feature or disable ``CONFIG_QCOM_MEM_OFFLINE`` merely to pass a build.

**Critical next-stage blocker: generic IOMMU and Qualcomm ARM SMMU:**
old core ``drivers/iommu/iommu.c`` uses removed ``iommu_param`` and
``iommu_ops`` callbacks; Qualcomm 5.4 ARM SMMU/KGSL remains tied to the
old core and GPU memory APIs. Port the upstream 6.1 IOMMU core and then
reapply vendor hooks with correct callbacks and testing. DRM/TTM,
legacy storage, Wi-Fi and firmware interfaces contain further major
5.4 -> 6.1 API drift. An object-level build success does not establish
vendor KMI compatibility, DT functionality, or device bootability.

Latest stage5 diagnostic files, on Ubuntu1:

* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage5-keep-going-diagnostic.log``
* ``/home/abc/sm8350-ack-port/audit/bsp-first-6.1-stage5-diagnostic-errors.txt``
* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage5-final-normal-Image.gz.log``
* ``/home/abc/sm8350-ack-port/audit/bsp-first-6.1-stage5-progress.txt``

``CONFIG_VENUS_BOOTTRACE=y`` and all original critical Qualcomm driver
configs remain on. No ``boot.img`` was created or flashed, and no phone
partition was modified. No ``Image.gz`` exists yet.

Stage 6: original Qualcomm SMMU and KGSL API bridge to ACK 6.1
----------------------------------------------------------------

**Compile-only milestone.** The experimental branch remains rooted in the
original 5.4 Qualcomm BSP with selectively migrated ACK 6.1 generic kernel
frameworks. Stage 6 started from ``be67a0988``; the first IOMMU checkpoint
was committed as ``e1eacb2e1``. Original 5.4 source, independent 6.1
reference tree, ROM, vendor_boot, DTBO, vbmeta, and all device partitions
remain untouched. Only ``Image.gz`` is a requested build artifact.

* **ACK 6.1 IOMMU core and original vendor page-table algorithms:** updated
  ``drivers/iommu/iommu.c`` to the real ACK6.1 generic core and restored
  original Qualcomm 5.4 ``io-pgtable.h`` data layout / allocator used by
  the corresponding original Qualcomm LPAE/S1/S2 implementations. The old
  three-argument page-size selector is local to ``io-pgtable-arm.c`` and
  checks the legacy bitmap. Replaced removed direct ``dma_pfn_offset``
  device field with the 6.1 bus DMA range map. This is NOT a replacement
  of the original Qualcomm SMMU driver with generic upstream SM8350 code.
* **SMMU device and domain lifecycle:** original ``arm-smmu.c`` now
  implements separate 6.1 ``iommu_ops`` (device probe, release,
  device_group, of_xlate, reservations) and ``iommu_domain_ops`` (free,
  attach/detach, map/unmap, TLB synchronization and hardware translation).
  Original secure page-table pools, power-domain code, Qualcomm SMMU
  implementation hooks, CB and Stream ID programming, ACTLR safety checks
  and page-table formats remain. A probe wrapper returns an actual
  ``iommu_device`` after the Qualcomm original stream-map allocation.
  Registration runs after the original hardware reset, initialization and
  runtime PM setup because 6.1 registration probes existing clients
  synchronously. The removed 5.4 ``bus_set_iommu`` route is not stubbed.
  Stream-ID grouping moved from the 5.4 direct group-get during early
  ``add_device`` into 6.1 ``device_group`` to avoid recursive probing.
  Changes to device links and error paths preserve reference cleanup.
* **Qualcomm-specific IOMMU extension:** original 5.4 vendor Domain
  attributes and SMMU hard-translation, PTE lookup and IOVA coherency
  helpers are exposed by the original ARM SMMU implementation. The public
  6.1 IOMMU header retains standard split ops; vendor helpers explicitly
  reject domains which are not backed by Qualcomm ``arm_smmu_ops``.
  Qualcomm faults and ``iommu_fwspec->iommu_priv`` are retained to support
  original GPU/display/camera code. **ABI of this extended 6.1 header is
  not compatible with arbitrary immutable old vendor .ko modules.**
* **Full IOMMU subtree verification:** an actual
  ``make -k drivers/iommu/`` returned **0** and produced the thin
  ``drivers/iommu/built-in.a`` containing original ARM SMMU,
  ``arm-smmu-impl``, ``arm-smmu-qcom``, ``arm-smmu-debug``,
  ``io-pgtable-arm``, ``io-pgtable-arm-v7s``, Qualcomm logger and original
  DMA mapping objects. This is an archive build, **not** a completed
  ``vmlinux`` link, KMI check or device boot.
* **QCOM DMA attribute collision:** original 5.4 DMA bits 10 and 11 mean
  ``SKIP_ZEROING`` / ``NO_DELAYED_UNMAP``; ACK6.1 uses those bits for
  ``SYS_CACHE`` / ``SYS_CACHE_NWA``. To prevent dangerous in-tree
  collisions, original *private* Qualcomm attributes now use free bits
  18 and 19 while other vendor-specific flags are retained. Original
  Qualcomm mapping users compile with the same new header. **Do not
  assume compatibility with an immutable binary .ko using old bit 10/11
  semantics; audit prebuilt vendor modules before flashing.**
* **Qualcomm KGSL/Adreno targeted objects:** original
  ``kgsl.o``, ``kgsl_iommu.o``, ``adreno_ringbuffer.o``,
  ``adreno_dispatch.o``, ``kgsl_pool.o``, ``kgsl_pwrctrl.o``,
  ``adreno_a6xx_gmu.o`` and ``adreno_a6xx_hwsched_hfi.o`` each compiled.
  Added the original device-tree ``/memory/ddr_device_type`` lookup to the
  6.1 OF implementation, updated VMA flag helpers, original Adreno
  timestamps to ``timespec64``, dispatcher sysfs attribute groups,
  GPU shrinker registration/rollback, checked GENMASK, timekeeping,
  original GMU/HFI diagnostics and runtime DMA policy. OEM GPU power
  state-machine fallthrough is explicit and the cases are NOT disabled.
  Original IOMMU Domain attribute requests in KGSL now see the vendor
  helper declarations and compile; actual GPU secure firmware, power,
  IOVA mapping, userspace buffers, and cache attributes are untested.

**Critical remaining issues**

* The original Qualcomm ``drivers/gpu/msm/kgsl_bus.c`` still uses the old
  devfreq ``event_lock``, ``devfreq->min_freq`` and ``devfreq->max_freq``;
  ACK6.1 exposes PM QoS user requests and scaling limits instead. Its
  ``CONFIG_QCOM_DEVFREQ_ICC=y`` semantics must be kept intact, not replaced
  by no-op event locking or unused fields. Generic 5.4
  ``drivers/devfreq/devfreq.c`` also refers to 5.4-only fields. The next
  stage needs genuine ACK6.1 devfreq/governor + Qualcomm bandwidth voting
  migration and independent runtime frequency tests.
* The original ``drivers/soc/qcom/mem-offline.c`` is **not ported**. The
  5.4 ``CONFIG_OVERRIDE_MEMORY_LIMIT=y`` handler in
  ``arch/arm64/mm/init.c`` computed ``bootloader_memory_limit`` using the
  original DT ``mem-offline/offline-sizes`` and memory-bank boundaries.
  The 6.1 architecture init has not yet recreated this custom early
  memory reservation. Old code directly walks PUD/PMD/PTE, calls
  private ``split_map_pages()`` and ``release_freepages()`` (both now
  static in compaction code), uses old ``migrate_pages`` signature, and
  invokes ``create_pgtable_mapping`` which is ``__init`` on 6.1 and must
  NOT be used for runtime memory hotplug. The 6.1 memory model also uses
  P4D. It would be unsafe to fake ``bootloader_memory_limit`` as
  ``memblock_end_of_DRAM`` or to turn off ``CONFIG_QCOM_MEM_OFFLINE``.
  Preserve the complete source until the bootloader DT reservation,
  early memory cutoff, online/offline, migration and free-list handling
  can be correctly reimplemented and validated. A device test must
  verify actual allocated DRAM ranges before allowing memory removal.
* Whole-Image linking, SMMU/KGSL runtime functionality and compatibility
  with unchanged vendor partitions are not verified. The original
  display/camera, Wi-Fi, board DTB/DTBO, secure keymaster and other
  frameworks still contain multiple old-5.4-to-6.1 API incompatibilities.

Stage 6 logs and checkpoints (Ubuntu1):

* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage6-iommu-subsystem-second-full.log``
* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage6-qcom-smmu-lifecycle-final-object.log``
* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage6-kgsl-core-ringbuffer-dispatch-v2.log``
* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage6-kgsl-a6xx-gmu-hfi-power-4pass.log``
* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage6-devfreq-current-original-diagnostic.log``
* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage6-final-normal-Image.gz.log``
* ``/home/abc/sm8350-ack-port/audit/bsp-first-6.1-stage6-progress.txt``

``CONFIG_VENUS_BOOTTRACE=y`` and original Qualcomm core hardware config
remain on. No ``boot.img`` was generated; no device partition changed.

Stage 6 supplementary generic subsystem fixes
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

In the last stage-6 complete-build pass, additional original *generic*
Linux 5.4 ``drivers/tty/{tty_buffer,tty_jobctrl,tty_baudrate,pty,n_null}``
units and ``drivers/char/{mem,random}`` still used removed 5.4 TTY/driver
APIs. These were individually compared for Qualcomm/custom hooks (none
found), migrated to the corresponding ACK 6.1 generic implementations,
and built as their actual ``.o`` targets. Original Qualcomm-specific
serial/GENI and the debug boottrace code were not changed by these
substitutions. The complete Image.gz build remains unverified and should
be re-run after any new framework source updates.

The 6.1 ``drivers/iommu/`` archive check returned 0, but no full
``vmlinux`` link and no KMI/vendor binary test have succeeded. The
immutable vendor module and DT compatibility warning continues to apply.

The final stage-6 ``Image.gz`` attempt also reached original Qualcomm
``drivers/char/adsprpc.c`` and ``adsprpc_compat.c``, besides
``mem-offline.c``, old DRM/TTM and KGSL bus/devfreq mismatches. Generic
5.4 ``drivers/tty/sysrq.c`` still used removed 5.4 task logging and
workqueue APIs; this was migrated to upstream ACK6.1 generic sysrq
(without Qualcomm-specific hooks) and its object compiled successfully.
Original Qualcomm FastRPC and the memory offliner are retained and require
real porting in subsequent work; neither feature was disabled.

The last full compile attempt:
``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage6-after-tty-final-Image.gz.log``.
It did **not** produce Image.gz. That compilation was started before the
final generic sysrq object adaptation and therefore includes a stale
sysrq error; its Qualcomm FastRPC and mem-offline errors remain valid.


Stage 7: ACK 6.1 devfreq, FastRPC, KGSL and DRM/TTM framework migration
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

This is an **incremental compile-only checkpoint**, not a bootable Image.gz.

* Migrated generic devfreq core, event core and standard governors from
  matching ACK 6.1 source; preserved original Qualcomm devfreq ICC,
  CPU-frequency, DDR-bandwidth and memory-latency policies. A new
  ``devfreq_set_vendor_freq_limits()`` helper applies Qualcomm native-unit
  DDR-frequency limits without interpreting them as PM-QoS kHz. The
  original KGSL DDR vote now uses the 6.1 devfreq frequency table.
  Generic and Qualcomm ``drivers/devfreq/`` objects build successfully.
  Frequency scaling and thermal bounds **still need real device tests**.

* Reintroduced Qualcomm bandwidth/memlat tracepoints in
  ``include/trace/events/power.h``, and ported the OEM memlat CPU-idle
  sampling to the ACK 6.1 CPU-idle tracepoint. Preserved the actual PMU
  counter reads and fixed the dynamic CPU hotplug state registration.

* Retained original FastRPC and 32-bit ioctl translation. The removed
  5.4 compat user stack allocation helper is now scoped locally to
  FastRPC with the original bounds and ``access_ok()`` check. Ported
  diagnostics/fallthrough semantics for the updated compiler.
  ``drivers/char/adsprpc.o`` and ``adsprpc_compat.o`` build; their
  remote-DSP and 32-bit userspace behavior **has not been verified**.

* The original ``drivers/gpu/msm/`` (KGSL + Adreno A6xx + GPU
  governor + snapshot) tree builds with the ACK 6.1 devfreq and timekeeping
  APIs. Kernel panic notifier use now includes its 6.1 header.

* Generic DRM TTM was upgraded to the matching ACK 6.1 sources, since
  the original 5.4 TTM objects cannot use the existing ACK 6.1 TTM
  headers. ``drivers/gpu/drm/ttm/`` now builds. Generic
  ``drm_crtc_helper.o`` was also migrated and builds individually.
  Original OEM DRM bridge and display drivers remain present, and the
  **whole DRM tree is NOT yet ported**. The separate DRM tree build still
  fails in the original ``drivers/gpu/drm/bridge/lt9611uxc.c``:
  obsolete ``drmP.h``/DRM ABI, MIPI-DSI flags, old mode fields,
  I2C driver callback signatures and OF property types.

* Complete ``make Image.gz`` was attempted after all changes.
  The currently first-failing source is the **untouched**
  ``drivers/soc/qcom/mem-offline.c`` (18 errors). It requires a
  real 6.1 arm64 early memory-limit reservation, 4/5-level page table
  mapping, memory-hotplug mapping and compaction/migration API migration.
  Preserve the critical ``CONFIG_OVERRIDE_MEMORY_LIMIT=y`` design:
  do **not** hide its failure by disabling QCOM memory offlining,
  substituting ``memblock_end_of_DRAM()`` for the bootloader cutoff,
  or adding fake stubs. This is a runtime memory-corruption hazard.

Build artifacts verified:
``drivers/devfreq/built-in.a``, ``drivers/gpu/msm/built-in.a``,
``drivers/gpu/drm/ttm/built-in.a``, ``drivers/gpu/drm/drm_crtc_helper.o``,
``drivers/char/adsprpc.o``, ``drivers/char/adsprpc_compat.o``.

Ubuntu1 logs:
``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage7-devfreq-third-pass.log``,
``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage7-fastrpc-2obj-pass3.log``,
``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage7-kgsl-subtree-pass3.log``,
``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage7-drm-ttm-ack61-first.log``,
``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage7-drm-crtc-ack61-pass1.log``,
``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage7-drm-subtree-pass1.log``,
``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage7-final-full-Image.gz.log``.

The original 5.4 device BSP source tree was untouched, vendor drivers
remain enabled and ``CONFIG_VENUS_BOOTTRACE=y`` remains set.
No ``Image.gz`` or ``boot.img`` was produced, and no partitions
or ROM contents were altered. Userspace/vendor KMI, runtime init, GPU
frequency scaling and fastRPC require device validation before flashing.


Stage 8: 6.1 memory-hotplug, Qualcomm GLINK, DMA-BUF and DRM work
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The entire port is still a **compile-only work in progress**. As before,
the 5.4 vendor BSP remains the device-specific hardware baseline, with
the matching ACK 6.1 generic APIs migrated forward in the 6.1 worktree.
Nothing has been flashed and no boot image has been assembled.

Memory management and Qualcomm memory offlining
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

* Reinstated the 5.4 bootloader-memory upper bound in
  ``arch/arm64/mm/init.c`` **before** reducing the available boot
  memblock from original DT ``/mem-offline/offline-sizes`` properties.
  Replaced removed ``memblock_max_addr()`` with a local 6.1 region
  iterator. Retained ``CONFIG_OVERRIDE_MEMORY_LIMIT=y`` and
  ``CONFIG_QCOM_MEM_OFFLINE=y``.
* Added a non-``__init`` arm64 architecture helper for the OEM
  PASR memory-online/offline linear mappings. It uses 6.1 PTE validity
  management if the architecture uses PTE granular direct maps,
  otherwise the 6.1 dynamic ``__create_pgd_mapping()`` and
  ``__remove_pgd_mapping()`` routines; no firmware stub was added.
  **Unverified critical memory mapping behavior:** page-table alias,
  coherency, runtime range validity, and partial rollback must be
  tested independently before any physical phone boot.
* Reused actual 6.1 compaction page isolation and free-page release
  algorithms rather than modifying buddy free lists by hand.
  Preserved migration with updated ``migrate_pages()`` signature.
  Replaced the original single-word movable-zone bitmap (which could
  overflow on enough memory sections) with a size-checked allocated
  bitmap and DT-bank clipping. **Memory hotplug, offlining, DDR
  retention, and return to online are NOT yet runtime verified.**
* Individual ``arch/arm64/mm/init.o``, ``arch/arm64/mm/mmu.o``,
  ``mm/compaction.o`` and ``drivers/soc/qcom/mem-offline.o``
  compiled with the real venus config.

Qualcomm communication, power and DMA
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

* Migrated original ``mem_buf_dma_buf.c`` exporter to Linux 6.1
  ``iosys_map`` DMA-BUF vmap/vunmap API, retaining original mapping
  ownership and release behavior. Converted ``smcinvoke.c``
  pointer and length logging to size-correct types.
* Restored original Qualcomm out-of-band RPMSG/GLINK endpoint and
  driver ``signals`` interface in ``include/linux/rpmsg.h`` and
  the existing SPSS driver registration declarations. Original
  serial-modem signal callbacks and transport implementation were
  **not** disabled. Adapted ``rpmsg_core`` removal callback to the
  6.1 bus signature and legacy GLink negotiation fallthrough.
* ``drivers/rpmsg/{rpmsg_core,qcom_glink_native,qcom_glink_spss}.o``,
  ``drivers/soc/qcom/{glink_pkt,glink_probe,smcinvoke,pmic_glink,
  altmode-glink,mem_buf_dma_buf}.o`` all compile individually.
  Fixes to PMIC/Type-C logging are printf-only (no change to wire
  protocol or charging policy). GLINK modem/control and DSP runtime
  communication are still untested.

Generic DRM framework
^^^^^^^^^^^^^^^^^^^^^^^

* Preserved original ``drivers/gpu/msm/`` KGSL/Adreno hardware
  driver and ``CONFIG_QCOM_KGSL=y``. Updated the original
  ``bridge/lt9611uxc.c`` API for 6.1 (mode refresh, I2C
  callback, DRM bridge and MIPI flag changes). It now compiles.
* Paired generic KMS/atomic/GEM/PRIME/FB helpers with the matching
  6.1 headers and callbacks. Restored 6.1 GEM ioctl GETFB2 and
  adapted the build selection so obsolete DRM legacy core objects
  are compiled only under the existing ``CONFIG_DRM_LEGACY`` option,
  without changing the device config or removing OEM DRM bridge
  drivers.
* Individually tested the changed DRM GEM, PRIME, framebuffer,
  ioctl, atomic and bridge objects. **The full DRM tree and
  complete kernel are not compiled or linked yet**. Other original
  5.4 generic DRM subsystems still use removed 6.1 interfaces and
  require systematic matching source/API migration.

Reproduction and next steps
^^^^^^^^^^^^^^^^^^^^^^^^^^^^

Full build command:

.. code-block:: sh

   export PATH=/home/abc/android_kernel_xiaomi_sm8350_venus/Sdk/ndk/29.0.14206865/toolchains/llvm/prebuilt/linux-x86_64/bin:$PATH
   make O=/home/abc/sm8350-ack-port/out-6.1-bsp-first-venus ARCH=arm64 LLVM=1 LLVM_IAS=1 -j4 Image.gz

Important logs:
* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage8-memoffline-bitmap-pass.log``
* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage8-rpmsg-signals-native-glink-second.log``
* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage8-pmic-altmode-drmioctl-final-objects.log``
* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage8-final-after-glink-Image.gz.log``
* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage8-drm-full-eighth.log``

The latest full build attempt still failed, including the generic
``drivers/base/firmware_loader/{main,fallback}.c``,
``drivers/base/power/sysfs.c``, and old DRM generic interfaces.
Several Qualcomm PMIC, USB-C and DRM GETFB2 errors from that log
were fixed **after** the full build, and verified with individual
object recompiles. This last full build is therefore a record of the
previous failures, NOT evidence that the current entire tree builds.
There is no ``Image.gz`` or ``vmlinux`` link success.

Next critical work: port 6.1 firmware loader and PM runtime framework
to matching headers, finish modern DRM generic core, then iterate
remaining subsystem compilation and full vmlinux linking. Before
real-device flashing: validate 6.1 arm64 memory hotplug, KMI with the
unchanged vendor partitions, bootloader DT memory reservations, KGSL
and IOMMU, Qualcomm display, remoteproc, PMIC/charging, boottrace,
and secure-firmware compatibility.

``CONFIG_VENUS_BOOTTRACE=y`` remained enabled and no partition was
modified.


Stage 9: ACK 6.1 generic firmware/DRM, platform PM, and Qualcomm BSP
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Scope and methodology
^^^^^^^^^^^^^^^^^^^^^^

Continued from Stage 8 commit 89443a853 in branch
``port/venus-6.1-bsp-first``. This is still a *compile-only* port.
Only the 6.1 worktree was edited. No boot image, OTA, or partition
was written. The expected final deliverable remains only
``arch/arm64/boot/Image.gz``.

* Migrated complete generic ``drivers/base/firmware_loader/`` sources,
  Kconfig, fallback/sysfs machinery from the matching ACK 6.1 tree,
  preserving the original 5.4 ``/vendor/firmware/`` highest-priority
  firmware search path ahead of the existing ten overrides. This is
  essential for unchanged Android vendor firmware and DSP blobs.
  This subsystem **compiled as a whole**.
* Migrated ACK 6.1 generic DRM root/KMS core, 6.1
  ``drivers/gpu/drm/display/`` display helpers, core Makefile and
  Kconfig with downstream bridge/panel child build entries retained.
  Absent non-venus optional source directories were excluded from
  Kconfig traversal, **without changing the enabled venus DRM, KGSL
  and LT9611UXC options**. Original downstream display bridge,
  panel and Qualcomm Adreno hardware drivers were not overwritten.
  ``make drivers/gpu/drm/`` passed as a directory build. A complete
  vmlinux link and live display bringup have NOT been verified.
* Migrated matching ACK 6.1 generic ``drivers/base/power/`` runtime,
  sysfs, main and wakeup sources and regmap-irq source after explicit
  comparison for downstream vendor modifications.
* Adapted DDR statistics MMIO to 6.1 ``ioremap()``, retained real
  ``arch_timer_mem_get_cval()`` PDC suspend comparator by restoring
  the declaration for its existing 6.1 implementation. Both objects
  compiled.
* Retained Qualcomm SPSS real key/control and memory mapping, replaced
  removed kernel C standard library includes with Linux equivalents
  and corrected time/size/address formatting and ``copy_to_user()``
  error checks. SPSS and HWKM objects compiled.
* Adapted original ``msm_performance.c`` CPU hotplug locking,
  idle PMU sampling via real ``cpu_idle`` trace callback, and
  sensor/tracepoint printf formats. Retained 5.4 vendor
  ``scmi_memlat_vendor_ops`` and ``scmi_plh_vendor_ops``
  definitions and vendor protocol IDs 0x80/0x81 in the ACK6.1 SCMI
  header. The original Qualcomm SCMI protocol implementations still
  need architectural conversion to the modern SCMI transport, so
  functional PLH/Memlat support is NOT yet verified.
* Adapted CDSP and HVX cooling registration and preserved real CPU
  latency QoS operations. Corrected incorrectly dereferenced thermal
  error pointers. CDSPRM object compiled.
* Ported OEM EUD UART serial callback to 6.1, retained the vendor
  EUD type number 118 *locally* and fixed 32-bit MMIO masks. This
  number overlaps modern generic PORT_RDA=118; the RDA device
  is not selected for this venus configuration, but the collision
  requires a future compatibility audit. The EUD object compiled.
* Ported Type-C analog switch FSA4480 I2C driver to the 6.1
  ``void remove()`` signature and corrected atomic mode
  logging. The FSA4480 object compiled.
* Converted original Guest VM CPU isolation to the existing 6.1
  exported ``remove_cpu()`` and ``add_cpu()`` functions. Converted
  QBT fingerprint touch timestamps from removed ``struct timeval``
  and ``getnstimeofday()`` to 6.1 ``__kernel_old_timeval``
  (native arm64 two-long layout) and ``ktime_get_real_ts64()``
  without changing the userspace event ABI. Both objects compiled.
* Migrated Qualcomm Watchdog to 6.1 panic notifier include and
  existing seven ARM64 IPI type slots. Kept watchdog enabled.
  The optional legacy ``CONFIG_QCOM_IRQ_STAT`` path requires a
  further 6.1 per-IPI accounting rewrite if that option is enabled.
  Watchdog object compiled.
* Corrected Qualcomm RIMPS Memlat ``kobj_type.default_attrs``
  to actual 6.1 ``default_groups`` and preserved all sysfs
  attributes. Adapted CPU hotplug locks and ensured the callback
  registration does not deadlock under ``cpus_read_lock()``.
  Original RIMPS object compiled.

A major Stage 9 milestone: ``make ... -k -j6 drivers/soc/qcom/``
completed successfully, producing ``drivers/soc/qcom/built-in.a``.
The previous ``drivers/gpu/msm/built-in.a`` and the new
``drivers/base/firmware_loader/built-in.a`` are present.

Whole-kernel diagnostic build and next dependencies
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

Several normal ``Image.gz`` retries uncovered additional OEM driver
breakage, each subsequently compiled in isolation. The following
whole-kernel compile attempt was then run in **diagnostic keep-going
mode**, not as a successful build:

.. code-block:: sh

   make O=/home/abc/sm8350-ack-port/out-6.1-bsp-first-venus \
        ARCH=arm64 LLVM=1 LLVM_IAS=1 -k -j6 Image.gz

Diagnostic log:
``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage9-full-keepgoing-first-Image.gz.log``

This run was intentionally stopped after more than 25,000 lines and
over 3,600 compiler diagnostics so that a full source-compatibility
audit could be made without spending time rebuilding downstream
WLAN files while generic interfaces are still outdated. Most
diagnostics cascade from a smaller number of core API mismatches.
Representative generic blockers:

* Block layer ``include/linux/genhd.h``, ``blkdev.h``,
  inline crypto ``keyslot-manager.h``, DM, UFS, MMC and SCSI.
* Generic device core, NVDIMM, DMA-BUF, SPI, MTD, net PHY and USB
  protocol helpers.
* Thermal core, media V4L2, Android binder/staging, remoteproc and
  Qualcomm platform/firmware extensions.
* **Critical** Qualcomm DWC3 USB/Type-C, battery charger and
  QSEECom must be ported against the matching ACK interfaces, not
  overwritten with unrelated generic drivers.
* 5.4 WLAN QDF headers referenced libc ``stdarg.h``, which is
  missing from an arm64 kernel build with ``-nostdinc``.
  These includes were replaced with the 6.1 in-kernel
  ``linux/stdarg.h`` equivalents. A targeted WLAN compile
  advanced past those headers but still fails because 5.4
  ``tasklet_init()`` uses an incompatible function pointer
  cast; that conversion must be done with a real wrapper/context
  preserving QDF callback lifetime semantics, not by disabling
  ``-Wcast-function-type``.
* SCMI Qualcomm legacy extension and its underlying ARM SCMI
  protocol framework still need matching ABI migration.

Important: ``Image.gz`` is **NOT created**. There is no claim
of a complete ``vmlinux`` link, ABI/KMI compatibility, boot,
touch, modem, WLAN, display, charger, suspend, hotplug or secure
firmware operation. 6.1 memory-hotplug mappings from Stage 8 remain
unverified and require a separate boot safety review.

Stage 9 focused logs also include:

* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage9-fw-loader-pm-first.log``
* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage9-drm-core-ack61-pass1.log``
* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage9-eud-fsa4480-pass1.log``
* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage9-wdt-runtime-pass1.log``
* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage9-rimps-memlat-pass1.log``
* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage9-qcom-subtree-keepgoing.log``
* ``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage9-qcacld-headers-second.log``

Next stages should first make the matching ACK 6.1 block/inline
crypto and device core compile against the generic headers, then
backport actual Qualcomm storage, USB, charger, QSEECom and WLAN
interfaces without removing vendor features. A subsystem object
compiling is not a runtime validation. Do not flash until every
enabled device-critical component is verified and ``Image.gz``
build succeeds.

Stage 10: ACK 6.1 block, driver core, DMA-BUF, DM and MMC core
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The work remains entirely in the isolated 6.1 BSP-first checkout.
The original Xiaomi 5.4 source and ROM/vendor partitions were not touched.
No boot.img was generated and no partitions were flashed.

* The original 6.1 block/ sources already matched ACK. Removed the
  obsolete conflicting 5.4 genhd.h header and migrated 44 includers
  to the real 6.1 blkdev.h interfaces. Fixed the Qualcomm block
  rename driver to hold and release a real block_device reference,
  instead of calling the removed get_gendisk API.
* Aligned the generic drivers/base and drivers/base/power sources
  with 6.1 device model, fw_devlink and PM domain interfaces.
  Preserved customized firmware-loader and Qualcomm SoC source.
* Aligned 6.1 DMA-BUF, dma_fence, dma_resv and dma_heap sources with
  the matching ACK. Preserved Qualcomm secure-buffer destructor
  and synchronous release implementation using __fput_sync, and
  MSM ION-backed DMA-BUF heaps.
* Aligned generic Device Mapper sources with ACK 6.1, preserving
  DM_CRYPT, DM_DEFAULT_KEY, DM_VERITY, DM_BOW, DM_USER and Android
  DM_VERITY_AVB. The AVB error handler is called in the real 6.1
  restart-on-corruption branch, with its bio_alloc and bio_reset
  interfaces ported. This behavior is compile-tested ONLY; do not
  assume vbmeta invalidation is runtime-safe.
* Aligned the generic MMC core/ and its block-queue/inline-crypto
  code with 6.1; preserved the Qualcomm host hardware source.
* Ported the QDF bottom-half callback to a type-safe tasklet_setup
  adapter. Real void-pointer callback and lifetime are preserved.

Successful real compilation targets:

  drivers/base/, drivers/dma-buf/, block/, drivers/md/,
  drivers/mmc/core/, drivers/soc/qcom/ and
  drivers/staging/qcacld-3.0/core/hdd/src/wlan_hdd_sysfs_dp_trace.o

Final focused build log:
  /home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage10-final-subtrees.log

Whole Image.gz diagnostic (keep-going mode) did NOT succeed.
The failed run logged 25946 lines / 3415 textual error occurrences,
including repeated cascades and QDF errors from before its adapter fix.
  /home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage10-full-Image.gz.log

Remaining critical issues:
* Original 5.4 UFS/QTI ICE still depends on keyslot-manager and older
  hba structures; full drivers/ufs ACK 6.1 architecture plus the
  5.4 Qualcomm hardware-wrapped-key and DT resource behavior require
  a verified migration. The storage encryption path MUST NOT be stubbed.
* Original MMC host/CQHCI, Qualcomm SDHCI/crypto hardware remains
  on old 5.4 interfaces. The generic MMC core compiling is insufficient.
* SCSI, NVDIMM, USB/DWC3/Type-C, thermal, media, network, SPI,
  remoteproc, Qualcomm battery, QSEECom and SCMI remain unported.

CONFIG_VENUS_BOOTTRACE=y remains selected. There is NO bootable
Image.gz or vmlinux, no claim of runtime ABI/KMI or device verification.
Do not flash this work-in-progress kernel.

Stage 11: Native ACK 6.1 UFS plus Qualcomm wrapped-key backend
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The isolated 6.1 working tree was rebased from Stage 10 commit
c5ad34369. No original 5.4 source, ROM, vendor or device partition
was modified. No boot.img or other Android image was produced.

* Integrated native ACK 6.1 drivers/ufs/core and drivers/ufs/host,
  replacing legacy drivers/scsi/ufs in Kbuild. The old downstream
  directory remains in Git as a reference for further vendor ports,
  but is not linked into vmlinux. Wired drivers/ufs through the real
  drivers/Makefile and drivers/Kconfig.
* Retained QTI and Xiaomi config options SCSI_UFSHCD_QTI,
  SCSI_UFS_CRYPTO_QTI and MI_MEMORY_SYSFS, all enabled.
  Updated Qualcomm Kconfig dependency on RESET_CONTROLLER to a select
  to resolve a real Kconfig cycle against QCOM_SCM.
* Ported UFS crypto to the 6.1 blk_crypto_profile low-level ops.
  Qualcomm QTI variant receives the original blk_crypto_key, including
  full wrapped bytes, instead of truncating keys to the UFS native
  crypto_cfg representation. Program, evict and software-secret
  derivation now call the original, real Qualcomm crypto_qti_* backend,
  including HWKM when CONFIG_QTI_HW_KEY_MANAGER=y. This supports
  hardware-wrapped key *compilation*, NOT runtime decryption proof.
* Qualcomm ICE recognizes vendor resource names ufs_ice and
  ufs_ice_hwkm, with native ice and ice_hwkm alternatives. Missing
  required hardware mapping or crypto initialization reports an
  actual error, not a fake success or silently disabled encryption.
* Migrated Xiaomi mi-memory sysfs/proc source, actual UFS device
  registration and cleanup, and original error history to the
  6.1 host. Legacy error counters that no longer exist use actual
  6.1 UFS event counts instead of arbitrary fake values.
* Aligned native ACK 6.1 SCSI generic core while keeping downstream
  controller subdirectories unchanged. Added optional ACK 6.1 Kconfig
  subtrees mpi3mr and elx to maintain Kconfig parsing. Replaced
  old generic loop and brd drivers with matching 6.1 implementations
  while retaining the Qualcomm virtio crypto source for later port.
* Updated generic MFD core to ACK 6.1 and corrected Qualcomm I2C PMIC
  remove callback to its actual 6.1 void signature. Adapted SRAM
  list comparator constness and syscon fallthrough annotation.
* Corrected HDCP2 stop-state handling (explicit break) and changed
  the removed kzfree() call to secure kfree_sensitive().

The following targets compiled in real build invocations:
  drivers/ufs/, drivers/scsi/, drivers/block/, drivers/mfd/,
  drivers/soc/qcom/, drivers/misc/sram.o and
  drivers/misc/hdcp_qseecom.o.

Build logs:
  /home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage11-ufs-mi-first.log
  /home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage11-scsi-first.log
  /home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage11-core-storage-check.log
  /home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage11-block-loop-brd.log
  /home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage11-mfd-sram-second.log

The full Image.gz build STILL fails. Early failures progressed from
block/loop and brd, to MFD and Qualcomm HDCP. A successful focused
build DOES NOT establish successful Image.gz, vmlinux link, UFS
hardware power sequencing, correct FBE hardware keys, device boot,
display, WLAN, charging, modem or the vendor partition ABI.

Next priorities: compile-test further generic drivers, Qualcomm
USB/DWC3 and Type-C, battery charger, QSEECom, 6.1 SCMI and MMC
host/CQHCI crypto; then perform full vmlinux KMI and boot safety
analysis. Retain CONFIG_VENUS_BOOTTRACE=y. Do not flash yet.

Stage 12: Android proc, QSEECom, NFC and generic DAX/SPI/NVDIMM
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

All changes build on Stage 11 commit 53fd135f6 in the isolated
ACK 6.1 BSP-first checkout. Original 5.4 sources and all device
ROM/vendor/boot/dtbo/vbmeta partitions remain unchanged.

* Ported four original Android uid_sys_stats /proc file operations
  to 6.1 proc_ops, and converted PDE_DATA to pde_data. Original
  UID CPU accounting, remove UID range, UID I/O, procstat behavior
  remains implemented; its object compiled.
* Ported original QSEECom secure-world driver to 6.1 DMA-BUF
  iosys_map vmap/vunmap, correct CPU access error handling,
  and secure kfree_sensitive on release. Checked regular CPU
  mappings rather than casting I/O memory to a plain virtual
  pointer. Updated error format and two intentional switch
  fallthroughs. Original secure-world calls remain enabled.
* Ported 32-bit AArch32 compat QSEECom ioctl marshaling. This
  reimplements old compat_alloc_user_space semantics with the
  original compat user SP and 6.1 access_ok checks. Bounded
  old copy_in_user operations now do real copy_from_user then
  copy_to_user through temporary kernel storage, securely freed.
  No fake or unconditional-success compatibility functions.
  QSEECom native and compat objects compiled. Actual trusted
  application and 32-bit runtime calls have not been tested.
* drivers/misc/ entire subtree compiled successfully.
* Ported NFC Qualcomm I2C read/write format for size_t and
  corrected its remove callback to 6.1 void signature,
  preserving GPIO/regulator cleanup. NFC subtree compiled.
* Aligned NVDIMM generic core with matching ACK 6.1, preserving
  original downstream-only sources. Entire subtree compiled.
* Aligned generic DAX framework, PMEM and HMEM (kept original
  platform pmem subtree), and generic SPI/spidev/spi-mem sources.
  Retained original Qualcomm SPI-MSM GENI implementation and
  Kbuild configuration. DAX and SPI subtrees compiled.
* Corrected two old block2mtd number-unit fallthroughs with
  real 6.1 fallthrough annotations; object compiled.

A combined focused build returned 0 for all targets:
  drivers/misc/, drivers/nfc/qti/, drivers/nvdimm/,
  drivers/dax/, drivers/spi/, drivers/mtd/devices/block2mtd.o,
  drivers/ufs/, drivers/scsi/, drivers/soc/qcom/.

Log:
  /home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage12-final-subtrees.log

The three subsequent whole-kernel Image.gz diagnostics all
failed and produced NO Image.gz. Their first blockers progressed
from UID/QSEECom, to NFC/NVDIMM, to DAX/SPI and block2mtd. The
last block2mtd errors were resolved in a separately compiled
object, but a successful full kernel build is not claimed.
Next full diagnostic should expose any further 5.4/6.1 driver
and interface mismatch. More critical remaining work includes
MMC Qualcomm host/CQHCI QTI inline crypto, USB/DWC3, Type-C,
battery charging, thermal, media, remoteproc, ARM SCMI, complete
vmlinux link and runtime validation of Xiaomi firmware/VENDOR.

Preserve CONFIG_VENUS_BOOTTRACE=y and the actual QTI HWKM
wrapped-key security behavior. Do not flash this worktree yet.

Stage 13: generic USB framework, Qualcomm DWC3, WLAN CNSS2 and related
=======================================================================

Forward-port direction remains OEM SM8350 (5.4) into the ACK 6.1 target
worktree. The original 5.4 repository, ROM, vendor and device partitions
are not modified. Only kernel sources are changed; no boot.img is made.

Source changes in the target 6.1 worktree:

* Rebased generic MTD core, partition, char and oops files against ACK 6.1,
  preserving OEM Qualcomm QPIC NAND source and device-tree bindings.
* Kept original Qualcomm name-matched SLIMbus and techpack audio drivers,
  but introduced ``struct qcom_slim_device_id`` to separate their string
  identifiers from ACK 6.1's native numeric ``slim_device_id`` ABI.
  Updated legacy DMA mapping failure detection and SLIMbus logs.
* Updated Qualcomm SPMI driver remove callback to the ACK 6.1 void API.
* Rebased native 6.1 USB common/core logic, UIO, generic networking PHY,
  PPP, USB network adapters, keyboard serio and USB mass storage/UAS;
  preserved the OEM-specific drivers and Kbuild selections.
* Preserved Qualcomm USB boot-time marker logging in the native ACK 6.1
  USB core, rather than dropping it with the rebase.
* Ported Qualcomm high-speed and QMP USB PHY register mappings to the
  6.1 MMIO APIs with null/error handling; retained shared USB/DP PHY logic.
* Ported Qualcomm DWC3 core, gadget USB test selectors, xHCI platform
  software-node properties, USB role switch callback ABI and the vendor
  ``dwc3-msm.c`` glue. Kept real host/device control, USB link recovery,
  optional TCM/GSI, charging status logic and latency/performance votes.
* Migrated WLAN CNSS2 PCIe root-port lookup, DMA mask, CPU latency QoS,
  debug-only helpers and intentional firmware/power event transitions.
  No Wi-Fi functionality has been bypassed to get a compile pass.
* Rebased native 6.1 generic network, TUN, VETH and EHCI glue where needed.
  The original vendor-only sources remain in the target tree.

Verification (all targeted builds returned zero):

* ``drivers/mtd/ drivers/slimbus/ drivers/spmi/``
* ``drivers/usb/core/ drivers/usb/common/ drivers/net/phy/phylink.o
  drivers/uio/uio.o``
* ``drivers/usb/phy/ drivers/net/phy/ drivers/net/ppp/``
* ``drivers/usb/dwc3/`` including Qualcomm ``dwc3-msm.o``
* ``drivers/net/wireless/cnss2/`` including PCIe and QMI
* ``drivers/usb/storage/`` and generic network, EHCI, keyboard objects
* ``drivers/net/tun.o drivers/net/veth.o``

The eight serial, non-keep-going full ``Image.gz`` build diagnostics
returned 2. The final diagnostic is:

``/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage13-full-Image.gz-eighth.log``

It now stops at the native xHCI host ABI and touch input BSPs:
``drivers/usb/host/xhci*``, generic USB auxiliary drivers,
``drivers/input/touchscreen/synaptics_dsx`` (old DRM panel notifier),
``drivers/input/touchscreen/cyttsp5`` (I2C remove),
``drivers/input/touchscreen/fts_spi`` (userspace stdarg.h inclusion), and
``drivers/input/touchscreen/xiaomi/xiaomi_touch.h`` (old timespec).
Do not disable touchscreen, DRM blanking or power integrations to bypass
these errors. They require specific ACK 6.1 framework adaptations.

There is still **no successful vmlinux link or Image.gz**, no bootable
artifact, and no hardware runtime proof for USB, FBE keys, charging,
GPU/display or input. The preserved configuration includes:
``CONFIG_VENUS_BOOTTRACE=y``, ``CONFIG_SCSI_UFS_CRYPTO_QTI=y``,
``CONFIG_MI_MEMORY_SYSFS=y``, ``CONFIG_QTI_CRYPTO_COMMON=y``, and
``CONFIG_QTI_HW_KEY_MANAGER=y``. Next focus: xHCI + touch panel,
MMC host/CQHCI wrapped-key crypto, USB Type-C, charge/thermal and then
full Image.gz verification. Do not flash a kernel from this stage.

Stage 14: Venus xHCI, DRM panel/TS, USB gadget, Type-C and RTC 6.1 ABIs
======================================================================

Stage 14 continues the original OEM SM8350 (5.4) hardware BSP
**forward-port into ACK 6.1**. The OEM 5.4 repository, ROM, vendor,
boot partition and all other device partitions were not modified.
No boot.img was generated or installed.

Device-critical fixes:

* Restored real Qualcomm DRM panel blocking notifier support in the 6.1
  DRM panel structure and initialization, including register/unregister/
  call_chain APIs and the original blank/early-blank/refresh payload.
  The existing Qualcomm SDE producer and Synaptics DSX consumer retain
  their event path; no unconditionally successful fake hooks.
* Ported xHCI 6.1 host controller signature, hardware endpoint/event
  intentional fallthroughs, PCI probe HCD driver pointer, USB2 test
  selectors and native software-node properties. Entire xHCI host
  subtree compiled successfully.
* Ported Xiaomi touch event timespec64 and proc_ops, Synaptics DSX I2C
  remove and firmware handling, FTS SPI transfer delays and firmware
  service, FTS proc_ops/USB timings, Cypress touch firmware uevents,
  touch timestamps and teardown. The original touch stacks were not
  disabled to clear compiler errors.
* Ported AW8697 haptic real CPU latency QoS votes to 6.1, haptic driver
  I2C remove, PMIC power button log formats; reworked 6.1 generic RTC
  core while retaining downstream Qualcomm PM8xxx RTC alarm driver.
  Removed obsolete drivers/rtc/systohc.o build: 6.1 NTP kernel-time
  already handles the RTC 11-minute update via CONFIG_RTC_SYSTOHC.
* Rebased generic 6.1 UDC, USB FunctionFS (Android ADB), mass-storage,
  UAC1/UAC2 audio, serial, Ethernet and HID gadget core/source+headers.
  Preserved OEM Android configfs/UEVENT interface and Qualcomm USB boot
  timing markers; its gadget-register API now uses 6.1 registration.
* Kept real Qualcomm QDSS/GSI USB function drivers. Restored actual
  parent-device runtime PM get/put routines (not no-op shims), adjusted
  CDC reset request and Ethernet MAC generation, and kept function
  wake requests connected to real USB wakeup behavior. The exact USB3
  *function-selective* wakeup is not confirmed on this configuration:
  CONFIG_USB_FUNC_WAKEUP_SUPPORTED=n means that a real gadget-level
  remote-wakeup fallback is used instead. Test with real hardware later.
* Rebased native ACK 6.1 Type-C TCPM protocol and Type-C class/bus/mux,
  retimer, PD core and role switch interfaces, retaining Qualcomm UCSI
  GLINK and old platform-only controller code. UCSI packet size logs
  and intentional fallthroughs are corrected for 6.1. No charging or
  Type-C negotiation runtime tests have been performed yet.
* Ported the proprietary VL53L5 ToF SPI and I2C remove callbacks,
  and rebased generic input and I2C boardinfo implementation.

Verified successful *targeted* compilations (RC=0) are recorded under
/home/abc/sm8350-ack-port/logs and include:

- bsp-first-6.1-stage14-target-fifth.log
- bsp-first-6.1-stage14-rtc-haptic-third.log
- bsp-first-6.1-stage14-xhci-host-second.log
- bsp-first-6.1-stage14-gadget-sixth.log
- bsp-first-6.1-stage14-gadget-uac-next3.log
- bsp-first-6.1-stage14-typec-gadget-sensor-target3.log
- bsp-first-6.1-stage14-typec-role-second.log
- bsp-first-6.1-stage14-ucsi-input-target2.log
- bsp-first-6.1-stage14-i2c-boardinfo-target.log

Eight full, non-keep-going Image.gz builds were attempted. All exited
RC=2; final 6.1 whole-kernel diagnostic:

/home/abc/sm8350-ack-port/logs/bsp-first-6.1-stage14-full-Image.gz-eighth.log

It now gets past xHCI, USB gadget, Type-C and input, then stops
in generic I2C core/base/SMBus, Qualcomm I3C GENI, MSM poweroff
panic/reboot notifier, generic hwmon/thermal and downstream AMOLED
ECM plus media/tuners. This is the next forward-port batch. Major
future tasks also include Qualcomm MMC host/CQHCI wrapped-key FBE,
charging/thermal display, linker compatibility, and actual boot.
There is still **no linked vmlinux or Image.gz**, and no runtime
proof of USB/Type-C, touchscreen blanking, haptics or FBE. Keep
CONFIG_VENUS_BOOTTRACE=y, CONFIG_SCSI_UFS_CRYPTO_QTI=y,
CONFIG_QTI_HW_KEY_MANAGER=y, CONFIG_QTI_CRYPTO_COMMON=y and
CONFIG_MI_MEMORY_SYSFS=y. Do not flash this build.

Stage 15: ACK 6.1 generic I2C/I3C, native V4L2 and thermal core
================================================================

Scope: forward-port the original SM8350 Venus OEM hardware support into
ACK 6.1, preserving the read-only original 5.4 reference and the user's
ROM and all partitions. No boot.img, no flashing, only a potential final
``Image.gz`` once the whole kernel links.

Compilation progress
--------------------

* Rebased the generic I2C core (core-base, core-smbus, OF/ACPI/slave,
  I2C char-device and mux) and the ACK 6.1 I3C master/device core.
  Preserved the OEM Qualcomm GENI I2C/I3C controllers, porting GENI I3C
  logging types for numeric PIDs, addresses and error pointers without
  changing hardware commands or allocation semantics.
* Preserved genuine Qualcomm MSM poweroff/download/reboot panic notifier
  chains by including the native 6.1 ``linux/panic_notifier.h``.
* Ported the generic 6.1 HWMON thermal interop, retaining OEM Qualcomm
  AMOLED ECM temperature/current and display event monitoring with
  accurate integer/size print formats.
* Rebased matching generic media tuners and their required XC2028
  companion header, native media-controller and split V4L2 controls
  sources/Makefile, and 6.1 IR-I2C. These are generic common sources,
  not the Qualcomm camera or vendor display code. Qualcomm camera
  drivers must subsequently be tested against the new media API.
* Rebased generic ACK 6.1 thermal core/sysfs/helpers, native OF sensor
  model and governors while retaining the OEM Xiaomi ``mi_thermal_interface``
  source, QTI debugfs, OEM TSENS and QTI thermal device drivers in the
  build. Ported QTI PMIC thermal alarm and ADC-TM callbacks to real
  6.1 thermal-zone callbacks/OF registration and preserved their thermal
  trip calculation code. Adapted the QTI thermal debugfs to actual
  6.1 zone disable/enable APIs and converted delays to jiffies. Kept
  cpufreq CPU cooling enabled, adapting the 6.1 header for the existing
  ``CONFIG_CPU_THERMAL`` build symbol. Ported TSENS register MMIO reads
  from removed ``readl_relaxed_no_log`` to ``readl_relaxed``.

Targeted compilations with RC=0:

* ``bsp-first-6.1-stage15-bus-thermal-target-third.log`` — generic
  I2C, OEM Qualcomm I3C GENI, MSM poweroff and HWMON
* ``bsp-first-6.1-stage15-media-target-fifth.log`` — media tuner and IR
* ``bsp-first-6.1-stage15-i3c-target-first.log`` — native I3C subsystem
* ``bsp-first-6.1-stage15-media-core-reset-target-first.log`` — media
  controller, V4L2 core and both Qualcomm restart/panic drivers
* ``bsp-first-6.1-stage15-thermal-generic-debug-target2.log`` — native
  6.1 CPU cooling and adapted QTI thermal debugfs

The other QTI thermal subtree has *not* passed compilation: see
``bsp-first-6.1-stage15-thermal-target-fourth.log``. The critical
outstanding incompatibilities are the OEM Qualcomm multi-sensor
``of_thermal_handle_trip_temp`` / sensor notifier chain in TSENS,
ADC-TM5/7, BCL and QMI sensors; old ``sched_isolate_cpu`` / CPU
unisolate APIs; and the **Xiaomi MIUI thermal_message sysfs ABI**.
The original 5.4 ``thermal_core.c`` owned ``thermal_message_dev``
including ROM-facing controls (sconfig, balance_mode, boost, temp_state,
CPU limits and charger/board sensor parameters). The native 6.1 core
no longer provides that device or exported ``thermal_class``; simply
keeping ``CONFIG_MI_THERMAL_INTERFACE=y`` **does not restore that
runtime ABI**. Port the OEM sysfs device/attributes to 6.1 with correct
lifetime and thermal-zone integration before any hardware boot trials.
QTI multi-sensor callbacks and CPU throttling must also be ported for
real operation, not replaced with no-ops or disabled drivers.

Three non-keep-going whole ``Image.gz`` compilations were attempted:

* ``bsp-first-6.1-stage15-full-Image.gz-first.log`` — native generic
  I3C core API mismatch, now resolved in targeted compile
* ``bsp-first-6.1-stage15-full-Image.gz-second.log`` — 5.4 media/V4L2,
  generic thermal framework and Qualcomm panic notifier API mismatches;
  media and notifier components now resolved in targeted compile
* ``bsp-first-6.1-stage15-full-Image.gz-third.log`` — next blockers
  generic CEC / RC IR and 6.1 Power Supply core/sysfs. OEM quick-charge,
  wireless TX and reverse-charge properties must be retained during
  later power-supply migration, not dropped to silence errors.

All complete compilations returned RC=2. There is still no linked
``vmlinux`` or ``Image.gz`` and no device boot test. Real Type-C,
charging, thermal, touchscreen and FBE behavior remain unverified.
Keep ``CONFIG_VENUS_BOOTTRACE=y``, ``CONFIG_SCSI_UFS_CRYPTO_QTI=y``,
``CONFIG_QTI_HW_KEY_MANAGER=y``, ``CONFIG_QTI_CRYPTO_COMMON=y``,
``CONFIG_MI_MEMORY_SYSFS=y``, ``CONFIG_QTI_THERMAL=y``,
``CONFIG_MI_THERMAL_INTERFACE=y`` and ``CONFIG_THERMAL_TSENS=y``.

Continue with the genuine Qualcomm thermal notifier/MIUI sysfs ABI,
native power-supply and charger API, media CEC/RC, then MMC/CQHCI and
remaining link blockers. None of these compile-only patches prove that
it is safe to boot or flash the device.

Stage 16: Xiaomi charging and thermal_message ABI; CEC/RC, VB2 and CVP
=======================================================================

This stage advanced the VENUS OEM 5.4 BSP inside the *separate* editable
Android ACK 6.1 worktree only. The original OEM source and the device ROM,
boot/vendor partitions and metadata were not modified. Build output remains
``Image.gz`` only; do not create or flash ``boot.img``.

Xiaomi charger and board thermal interoperability
--------------------------------------------------

* Ported the generic ``power_supply_core.c`` and ``power_supply_sysfs.c``
  to native ACK 6.1 with blocking power supply notification and current
  battery information layouts. Reinstalled the OEM Qualcomm charging
  thermal cooling registration/unregistration on the real power supply
  deferred probe/unregister paths instead of discarding the limit device.
* Appended the four original Xiaomi charging properties to the 6.1 power
  property enum and sysfs table: ``quick_charge_type``, ``tx_adapter``,
  ``signal_strength`` and ``reverse_chg_mode``. The OEM quick/fast/flash/
  supercharge and wireless charger adapter enums are preserved. This
  keeps the vendor userspace charging property names without changing
  existing upstream 6.1 enum ordinals. Retained the OEM Venus GLINK battery
  driver and adapted its 64-bit/size/atomic logging types.
* Created ``drivers/thermal/mi_thermal_message.c`` from the actual OEM
  5.4 thermal_message implementation: the new 6.1 thermal class child
  ``/sys/class/thermal/thermal_message`` exposes the original 14 OEM
  controls and status attributes (sconfig, balance_mode, boost,
  temp_state, cpu_limits, board_sensor, board_sensor_temp,
  board_sensor_second_temp, charger_temp, modem_limit,
  market_download_limit, flash_state, wifi_limit,
  poor_modem_limit). The original temperature cache requires real data
  written by userspace and rejects absent/stale samples (30-second
  validity); it is not replaced by a hard-coded board temperature.
  The existing Xiaomi screen-state / USB-online thermal add-on attaches
  to this new class child. Class registration is after the generic 6.1
  core initcall; actual device init order is not yet boot tested.
* Ported original Xiaomi ``cpu_limits`` frequency cap to real ACK 6.1
  cpufreq cooling / freq QoS and registered/unregistered the native CPU
  cooling device list, retaining existing governor logic. These are
  compilation proofs; runtime frequency and cooling tests remain required.

Generic and vendor video, USB media, Bluetooth and radio
---------------------------------------------------------

* Copied generic ACK 6.1 CEC and IR/RC source implementations; retained
  the OEM enabled Tango IR keymap identity. Rebased complete generic
  videobuf2 core, DMA memory backends, V4L2 bindings and ``frame_vector``.
  Rebased generic USB UVC and GSPCA source while retaining OEM Qualcomm
  camera / codec implementation.
* Forward-ported the actual Qualcomm SYNX and CVP DSP/video source:
  type-correct log fields, CVP state-machine fallthroughs preserved,
  ``compat_ptr`` include, PM QoS -> CPU latency QoS, native MMIO mapping,
  native debugfs lookup API (balanced dentry put on success), and
  ``dma_buf_vmap/vunmap`` mapped with ACK 6.1 ``iosys_map`` lifetime object,
  retaining actual map/unmap and failure handling. This is not evidence
  of DSP firmware protocol compatibility or a functioning hardware codec.
* Kept the original Qualcomm Bluetooth clock controls and RTC6226 FM
  driver, adapting the kernel log/atomic, I2C remove-void callback and
  explicitly annotated RDS AF/PS fallthrough with no feature disable.

Actual targeted builds (all RC=0) have logs in
``/home/abc/sm8350-ack-port/logs/``:

* ``bsp-first-6.1-stage16-thermal-message-cpufreq-target-first.log``
  (Venus power supply / MIUI thermal message / CPU cooling)
* ``bsp-first-6.1-stage16-power-supply-dir-target.log`` (power supply)
* ``bsp-first-6.1-stage16-cec-rc-target-first.log`` (generic CEC / IR)
* ``bsp-first-6.1-stage16-videobuf2-target-first.log`` (VB2)
* ``bsp-first-6.1-stage16-msm-video-uvc-target-second.log`` (SYNX,
  CVP ioctl, USB UVC, GSPCA and watchdog)
* ``bsp-first-6.1-stage16-cvp-hfi-debug-target.log`` (CVP HFI,
  CPU latency QoS, Qualcomm debugfs)
* ``bsp-first-6.1-stage16-cvp-main-target-second.log`` (CVP main)
* ``bsp-first-6.1-stage16-cvp-smem-target-second.log`` (CVP DMA-BUF
  mapping, actual iosys_map ABI)
* ``bsp-first-6.1-stage16-cvp-buf-synx-target-first.log`` (CVP buffers)
* ``bsp-first-6.1-stage16-cvp-target-third.log`` (entire CVP source tree)
* ``bsp-first-6.1-stage16-bluetooth-radio-target-second.log``
  (QTI Bluetooth power and RTC6226 radio).

Whole ``Image.gz`` attempts
---------------------------

Five separate, non-keep-going complete ``Image.gz`` builds were attempted:

1. ``bsp-first-6.1-stage16-full-Image.gz-first.log``: VB2 API mismatch
   (subsequently rebased / target-built)
2. ``bsp-first-6.1-stage16-full-Image.gz-second.log``: Qualcomm SYNX,
   CVP, watchdog, generic USB video, old QTI thermal (most video fixed)
3. ``bsp-first-6.1-stage16-full-Image.gz-third.log``: Qualcomm CVP
   common 5.4 format/state-machine errors (fixed)
4. ``bsp-first-6.1-stage16-full-Image.gz-fourth.log``: Qualcomm QTI
   multi-sensor thermal API, RTC6226 FM, BT clock (FM and BT fixed)
5. ``bsp-first-6.1-stage16-full-Image.gz-fifth.log``: remaining QTI
   thermal sensor/trip notification, generic ACK6.1 OPP API, EDAC,
   and BTFM SLIM codec errors (next migration blockers)

**All five whole builds returned RC=2. No vmlinux link success and no
Image.gz produced.** Do not use these sources as a boot-ready kernel.

Critical remaining functionality: the OEM 5.4 QTI thermal framework
provided a multi-sensor ``of_thermal_handle_trip_temp`` notifier and
per-sensor ``thermal_zone_of_device_ops``, not present in native ACK 6.1.
These are used by Qualcomm TSENS, ADC-TM5/7, QMI sensors and battery
current limiting. Qualcomm CPU ``sched_isolate_cpu`` / ``sched_unisolate``
APIs are absent. The old framework's multi-sensor semantics, IRQ trips,
CPU hotplug behavior and ROM throttling MUST be ported/tested: no no-op
thermal adapter, removal of protection or bypassing with disabled config
is acceptable. The new Xiaomi thermal_message and charger compiles but
has **not** been runtime validated against the stock ROM; check probe
ordering, sysfs, charging limits and actual temperature output on a safe
hardware test only after image/build, link and boot prerequisites pass.

Keep ``CONFIG_VENUS_BOOTTRACE=y``, ``CONFIG_SCSI_UFS_CRYPTO_QTI=y``,
``CONFIG_QTI_HW_KEY_MANAGER=y``, ``CONFIG_QTI_CRYPTO_COMMON=y``,
``CONFIG_MI_MEMORY_SYSFS=y``, ``CONFIG_MI_THERMAL_INTERFACE=y``,
``CONFIG_THERMAL_TSENS=y`` and ``CONFIG_QTI_THERMAL=y``.
Additional blockers at stage end: native OPP, EDAC and Qualcomm BTFM
SLIM APIs. Full QTI and Xiaomi runtime behavior and UFS FBE remains
unverified. The next work phase should fix those interfaces and rerun
real complete ``Image.gz`` builds; compiled objects alone do not prove
runtime correctness.

Stage 18: peripheral builds and native display interfaces
==========================================================

The worktree was continued from its uncommitted Stage 17 state. Inputs
were preserved at /home/abc/sm8350-ack-port/audit/
stage18-baseline-20261123-204517. No commit or device write was performed.

Changes made
------------

* Restored original audio metadata, render/clock/DSP-position and hwdep
  identifiers. Host checks against the original headers confirm metadata
  constants, layout, codec structures and ioctl encodings.
* Adapted audio QoS, IPA networking callbacks, camera/IR remove callbacks,
  IIO triggered buffers and kfifo to their native 6.1 interfaces.
* Kept Qualcomm video bitrate selectors CBR_VFR=2, MBR=3, MBR_VFR=4, CQ=5
  distinct from native CQ=2. Replaced empty video profiling time collection
  with monotonic timestamps and widened start/stop storage to 64 bits.
* Ported display flags, borrowed DSI mode data, refresh calculation,
  driver-owned panel pointers, encoder bitmaps and atomic callbacks.
* Migrated bridge access to native chains. The real detach implementation
  is available to downstream owners freeing a bridge before its encoder.
  DP IRQ failure and DSI/DP cleanup detach before freeing bridge storage.
* Restored Qualcomm DSI unicast/controller/delay/last-command semantics.
  Used native NO_HFP/HBP/HSA flags. BLLP flags use internal bits 16/17
  to avoid colliding with native HS_PKT_END_ALIGNED at bit 12.
* Used native firmware-node PWM acquisition with real early devres
  release, and matched the native void-returning panel registration API.
* Fixed MIUS calibration fallthrough, calibration-entry validation,
  controller-index validation, DSC version checks (1.1/1.2 only), Y420
  48-bit reporting, sort callbacks, error pointers and debug logging.
* Aligned Media Request Kconfig with the native implementation. Fresh
  venus_bsp61_defconfig generation matches the current working .config.

Validation
----------

Logs are under /home/abc/sm8350-ack-port/logs/:

* bsp-first-6.1-stage18-subsystems-final.log: EXIT=0 for audio, camera,
  video, IPA, RMNET, RMNET extensions and IIO directory builds.
* bsp-first-6.1-stage18-changed-objects-final.log: EXIT=0 for 86 modified
  C objects. msm_atomic.c is excluded because its native migration is
  separately recorded as incomplete.
* bsp-first-6.1-stage18-full-r29.log: complete Image.gz attempt EXIT=2.

Host UAPI and all 256 DSC-version predicate checks are recorded in audit/.
These checks do not establish phone, firmware or hardware operation.

Next required work
------------------

The whole build currently fails in six downstream DRM common files:
msm_atomic.c, msm_fb.c, msm_gem.c, msm_gem_prime.c, msm_drv.c, msm_smmu.c.
See audit/stage18-remaining-errors.txt for the exact observed diagnostics.

Port GEM object callbacks, reservation/fence ownership, PRIME mapping,
IRQ registration/unwind and vblank callbacks to native 6.1 lifetimes.
Do not blindly alias drm_gem_object_put_unlocked: the old free callback
expects dev->struct_mutex, which native GEM callbacks do not supply.
Audit locked and unlocked release callers before changing that lifetime.

There is no final BSP-first vmlinux or Image.gz and no clean full-build
or phone validation. Vendor_boot module loading, early crash recording,
SMMU/UFS/ICE/HWKM/FBE and all hardware/runtime gates remain open.

Stage 19: BSP-first full Image.gz build (2026-11-24)
====================================================

Current source is port/venus-6.1-bsp-first at 3d3248045 with the preserved
uncommitted earlier stages plus this stage. Inputs were captured in
sm8350-ack-port/audit/stage19-baseline-20261124-173214 before editing.
No commit, device operation, boot.img or DTB/DTBO output was performed.

Changes
-------

* Moved GEM free, PRIME pin/SG/vmap and VMA callbacks to native object
  functions. The BO list has an independent mutex, so native last-reference
  releases do not recursively acquire the legacy struct_mutex.
* Unified local/imported reservation ownership with drm_gem_object.resv;
  native GEM initializes/finalizes its internal reservation exactly once.
  Plane fence collection uses native multi-plane GEM helpers and CPU
  preparation waits for the matching read/write reservation usage.
* Propagated PRIME pin/attach errors and balanced DMA-BUF references.
  Separated VRAM allocation nodes from VMA records, which are freed earlier,
  and rolled back pages on SG allocation failure.
* Replaced old DRM driver IRQ hooks with driver-owned request/free and
  failure unwind; migrated vblank hooks to CRTC callbacks. Shutdown precedes
  mode object destruction, and workers/handlers are drained before callback
  storage is released. Worker creation checks error pointers before use.
* Added an unregister callback for the embedded KMS client: native DRM's
  default callback would kfree the embedded client. Registration failure
  unwinds the DP AUX library and subdrivers. Cleanup functions used in both
  init failure and exit paths now have normal text lifetime.
* Preserved original DP/MST protocol, VCPI, simulator, link training and
  optional AUX/CEC implementations as driver-private msm_dp symbols and
  types. They cannot be passed as native DRM DP objects. Original generic
  sources remain unchanged; provenance hashes are in stage19-dp-provenance.json.
  Private optional AUX device names use msm_dp_aux to avoid native collisions.
  The private MST bandwidth check now runs after complete atomic validation.
* Migrated Xiaomi procfs/debugfs and UTC timestamps. Fixed zero-length and
  trimmed-input ownership, bounded SMEM copies, formatting, empty-vsync
  division, and COLOR_INVERT accidentally entering DC_BACKLIGHT.
* Removed the duplicate temporary ARM64 TRNG flag. The native SMCCC driver
  remains its sole owner and performs real firmware capability detection.

Validation
----------

* Full incremental build passed, then a separate empty output directory was
  populated by build_venus_bsp61.sh. Its initial modpost found six real exit
  section mismatches; those were fixed in the responsible cleanup functions.
* Final full build: logs/bsp-first-6.1-stage19-clean-build-final.log, EXIT=0.
  It produced vmlinux, System.map and Image.gz with section checks enforced.
* Additional DEBUG_FS=y, DRM_DP_AUX_CHARDEV=y and DRM_DP_CEC=y object builds
  passed. A Radeon config selector was used only in this separate compile
  check to expose native DP helper options; it is absent from the Venus config.
* Extracted IKCONFIG equals the build config and the original working config.
  KGSL, WLAN, UFS/QTI crypto, HWKM, SMMU with bypass disabled by default, FBE,
  SELinux, Binder, KernelSU and VENUS_BOOTTRACE remain enabled.
* ELF AArch64, gzip integrity, ARM64 magic and in-memory header size versus
  ELF _end - _text passed. No unresolved strong symbols remain; optional
  weak BTF/EFI references are recorded separately. Exactly one TRNG flag exists.

Artifact
--------

/home/abc/sm8350-ack-port/artifacts/venus-6.1.176-bsp-first-stage19-UNTESTED.Image.gz
SHA256: 8d1e00fa3edec187022cf365d89489bc2622cc11e6df819b802d6d2fd4ffb1c6
Kernel release: 6.1.176-venus-bsp61-debug-g3d3248045d37-dirty

This is the first complete BSP-first host build, not phone boot proof.
See stage19-image-validation.json, stage19-embedded.config and
stage19-symbol-check.txt for the captured evidence.

Next gates
----------

1. Prove the exact ROM first-stage loader can work with immutable vendor_boot
   and its 42 Linux 5.4 modules, including the built-in replacement contract.
2. Validate old DTB/DTBO contracts, SMMU-v500/TBU and secure-domain transitions,
   UFS/ICE/HWKM/FBE and pre-metadata crash capture. Build success proves none
   of these runtime contracts.
3. Complete hardware/lockdep validation of GEM address-space/list locking,
   display client/IRQ teardown, secure buffer transitions, power and vblank,
   then Android/HAL functionality and sustained operation.

No phone boot, data mount or hardware validation has been performed.


Stage 20: display source-review fixes (2026-11-24)
================================================

All five actionable findings from the Stage 19 source review are addressed:

* GEM domain transitions now snapshot objects with nonzero references and
  process them outside the address-space list lock. Final release uses the
  same BO-to-list order. The snapshot never resurrects a zero-reference BO.
  Callback registration and removal have independent serialization, and
  active-list membership pins the address space even while VMAs are absent.
* Mapping admission closes before a transition. Existing mapping calls drain
  before snapshotting; allocations never hold list_lock, so memory reclaim
  can remove another GEM object. Only the transition owner may restore maps.
* DMA-BUF attachment and SG replacement is transactional. Attach/map failure
  keeps the previous valid ownership; only a successful replacement retires
  it. No ERR_PTR or stale SG is published, including after detached retries.
* KMS ERR_PTR/NULL returns now propagate to the component framework. DRM
  allocation occurs per bind attempt, failed binds clear drvdata, initial
  runtime-PM ownership is balanced, and partial KMS destruction has one owner.
* SMMU physical attach, GEM remap and client callback failures propagate.
  The current failed domain and earlier domains restored by that call are
  unwound. Existing attached domains are preserved. Saved DMA ops survive
  failed physical attach for retry. SCM rollback errors are reported.
* DSI allocation checks ERR_PTR and preserves errno. DSI/register-DMA clients
  use normal GEM reference release, balance vmap references, register only
  after complete initialization and unregister before freeing callback data.
  Display-owned command buffers clear controller aliases before teardown.

Host validation
---------------

``python3 scripts/venus-display-tests/run.py`` extracts current production
functions into six host fixtures. ASan/UBSan runs cover KMS ERR_PTR/NULL and
bind retries, physical SMMU failures, map admission and allocation failures,
DMA-BUF attach/map failures, nine domain restore failures, partial rollback,
close/snapshot and zero-ref release interleavings, in-flight map drain, and
DSI allocation/callback/ownership failures. OS, hardware and DRM teardown
primitives are mocked; this is not kernel lockdep or hardware evidence.

Full incremental Image.gz build in the previous Stage 19 clean output passed
with section-mismatch enforcement and no compiler warnings or errors:
``logs/bsp-first-6.1-stage20-build-final-r2.log``. Configuration is unchanged
from Stage 19. ELF AArch64, gzip, ARM64 header versus ELF _end - _text,
embedded IKCONFIG and absence of unresolved strong symbols passed.

Artifact: /home/abc/sm8350-ack-port/artifacts/venus-6.1.176-bsp-first-stage20-UNTESTED.Image.gz
SHA256: 2dfc2b74adefeabc6d5fa6898944c3872c290c72782893cb8dcfa7584d0364bd

Evidence: ``audit/bsp-first-6.1-stage20-progress.txt``,
``audit/stage20-image-validation.json``, ``audit/stage20-only.patch`` and
``audit/stage20-source-manifest.json``. The source baseline and prior dirty
worktree are preserved under ``audit/stage20-baseline-20261124-181836/``.

The earlier hardware/vendor_boot/DTB/DTBO/UFS/FBE/early-log gates remain open.
These five source fixes do not claim that every 6.1 port gap is closed.
No phone boot, flash, data mount, Git commit or push was performed.

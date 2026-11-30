// SPDX-License-Identifier: GPL-2.0-only
/* Diagnostic-only. See the paired image layout in diagnostics/build_images.py.
 * Uses the native ramoops pmsg header so the original 5.4 can read it after reset.
 * No allocation, scheduler, USB, storage, clock or printk dependency for marks.
 */
#include <linux/init.h>
#include <linux/io.h>
#include <linux/printk.h>
#include <linux/kmsg_dump.h>
#include <linux/memblock.h>
#include <linux/cpu.h>
#include <linux/sched.h>
#include <linux/device.h>
#include <linux/export.h>
#include <linux/venus_ramtrace.h>
#include <soc/qcom/watchdog.h>
#include <asm/barrier.h>
#include <asm/fixmap.h>
#include <asm/pgtable-prot.h>
#include <asm/mmu_context.h>
#include <asm/sections.h>

#define VENUS_PMSG_PA 0xb95f0000UL
static void __iomem *venus_ram_base = (void __iomem *)VENUS_PMSG_PA;
static bool venus_ram_handed_off;
static bool venus_early_recovery;
static bool venus_controlled_handoff;

bool venus_ramtrace_in_handoff(void)
{
	return venus_controlled_handoff;
}
EXPORT_SYMBOL_GPL(venus_ramtrace_in_handoff);

#if defined(CONFIG_VENUS_EARLY_CHAINLOAD) && CONFIG_VENUS_EARLY_CHAINLOAD_C_STAGE > 0
extern void __noreturn venus_chainload_from_c(void);
extern pgd_t init_idmap_pg_dir[];
static unsigned long venus_boot_t0sz;
static unsigned int venus_capture_count = UINT_MAX;
static bool venus_single_cpu_panic;
static bool venus_checkpoint_panic;

static int __init venus_checkpoint_panic_setup(char *value)
{
	return kstrtobool(value, &venus_checkpoint_panic);
}
early_param("venus_checkpoint_panic", venus_checkpoint_panic_setup);

static int __init venus_single_cpu_panic_setup(char *value)
{
	return kstrtobool(value, &venus_single_cpu_panic);
}
early_param("venus_single_cpu_panic", venus_single_cpu_panic_setup);

static int __init venus_capture_count_setup(char *value)
{
	unsigned int count;

	if (!value || kstrtouint(value, 0, &count) || count > 4096)
		return -EINVAL;
	venus_capture_count = count;
	return 0;
}
early_param("venus_capture_count", venus_capture_count_setup);

static void notrace venus_write_capture_record(u16 stage, unsigned long detail)
{
	void __iomem *p = (void __iomem *)VENUS_PMSG_PA;

	/* All other CPUs have been offlined and local exceptions masked.
	 * Rebuild a complete native record even after ramoops has taken over.
	 */
	__raw_writel(0, p);
	__raw_writel(0x36544e45, p + 12);
	__raw_writel(1, p + 16);
	__raw_writel(CONFIG_VENUS_EARLY_RAM_TRACE_COOKIE, p + 20);
	__raw_writel(0x20261124, p + 24);
	__raw_writel((u32)stage | ((u32)(u16)~stage << 16), p + 28);
	__raw_writel((u32)detail, p + 32);
	__raw_writel((u32)(detail >> 32), p + 36);
	__raw_writel((u32)__pa_symbol(_text), p + 40);
	__raw_writel(32, p + 4);
	__raw_writel(32, p + 8);
	dsb(sy);
	__raw_writel(0x43474244, p);
	dsb(sy);
}

static void notrace venus_restore_capture_idmap(void)
{
	/* The original extended boot idmap remains intact until free_initmem.
	 * Reinstall it explicitly after setup_arch has removed TTBR0 mappings.
	 * No allocator, linear mapping or cpufeature initialization is needed.
	 */
	asm volatile("msr daifset, #0xf" : : : "memory");
	/* Stop the local architectural clockevents before the 5.4 kernel
	 * reinitializes GIC/timers. The free-running counters keep running.
	 */
	write_sysreg(0, cntv_ctl_el0);
	isb();
	/* idmap_t0sz is initialized by paging_init(), not by head.S. Keep the
	 * actual boot TCR value instead of installing an invalid zero T0SZ.
	 */
	cpu_install_ttbr0(phys_to_ttbr(__pa_symbol(init_idmap_pg_dir)),
			 venus_boot_t0sz ?: (read_sysreg(tcr_el1) & TCR_T0SZ_MASK));
}

static void notrace venus_capture_early_console(void)
{
	/* The diagnostic identity map covers this normal-NC RAM. Used before
	 * SMP or after controlled device shutdown and secondary CPU removal.
	 * Populate the native ramoops console header for the original 5.4.
	 */
	void __iomem *p = (void __iomem *)0xb94f0000UL;
	struct kmsg_dump_iter iter;
	size_t len = 0;

	__raw_writel(0, p);
	kmsg_dump_rewind(&iter);
	if (!kmsg_dump_get_buffer(&iter, true, (char __force *)p + 12,
				 0x100000 - 12, &len))
		return;
	__raw_writel(len, p + 4);
	__raw_writel(len, p + 8);
	dsb(sy);
	__raw_writel(0x43474244, p);
	dsb(sy);
}

/* Only selected boot checkpoints match, before init memory is released.
 * Counted initcall checkpoints run in the init thread's process context.
 */
static noinline void __ref venus_maybe_chainload(u16 stage, unsigned long detail)
{
	if (stage == CONFIG_VENUS_EARLY_CHAINLOAD_C_STAGE) {
		if (((stage >= 0x420 && stage <= 0x427) || stage == 1072) &&
		    detail != venus_capture_count)
			return;
		if (venus_checkpoint_panic && venus_single_cpu_panic &&
		    venus_early_recovery && num_online_cpus() == 1 &&
		    raw_smp_processor_id() == 0)
			panic("VENUS_CHECKPOINT_PANIC_SELFTEST stage=%u count=%lu",
			      stage, detail);
		if (stage == 0x10a || (stage >= 0x410 && stage <= 0x417) ||
		    (stage >= 0x420 && stage <= 0x427) || stage == 1072) {
			/* Controlled, process-context checkpoint before device init.
			 * Use the architecture's kexec CPU shutdown path, not a WFE
			 * loop that would leave CPUs executing RAM reused by 5.4.
			 */
			/* A late async probe can fault while device_shutdown()
			 * waits for it. The single-CPU capture is still valid
			 * until we start offlining CPUs and replacing the idmap.
			 */
			if (!venus_single_cpu_panic || num_online_cpus() != 1 ||
			    raw_smp_processor_id() != 0)
				venus_early_recovery = false;
			if (stage >= 0x410) {
				venus_controlled_handoff = true;
				pr_emerg("VENUS_INITCALL_READBACK stage=%u count=%lu: shutting down devices\n",
					 stage, detail);
				device_shutdown();
				pr_emerg("VENUS_INITCALL_READBACK device_shutdown returned\n");
#if IS_BUILTIN(CONFIG_QCOM_WDT_CORE)
				/* device_shutdown has drained and blocked deferred probes. */
				qcom_wdt_capture_quiesce();
#endif
			}
			venus_early_recovery = false;
			pr_emerg("VENUS_SMP_READBACK online_before=%u\n", num_online_cpus());
			if (set_cpus_allowed_ptr(current, cpumask_of(0)))
				panic("VENUS_SMP_READBACK: cannot migrate to boot CPU");
			smp_shutdown_nonboot_cpus(0);
			pr_emerg("VENUS_SMP_READBACK online_after=%u cpu=%u\n",
				 num_online_cpus(), raw_smp_processor_id());
		}
		venus_restore_capture_idmap();
		venus_write_capture_record(stage, detail);
		venus_capture_early_console();
		venus_chainload_from_c();
	}
}
#endif

void notrace venus_ramtrace_mark(u16 stage, unsigned long detail)
{
	void __iomem *p = venus_ram_base;

	if (stage == 0x10)
		venus_early_recovery = true;
	if (stage == 0x109)
		venus_early_recovery = false;
#if defined(CONFIG_VENUS_EARLY_CHAINLOAD) && CONFIG_VENUS_EARLY_CHAINLOAD_C_STAGE > 0
	/* Explicit single-CPU diagnostic run, bounded to arch/subsys initcalls.
	 * maxcpus=1 must keep all secondary CPUs out of the old kernel; a panic
	 * cannot use the sleeping CPU hotplug shutdown path.
	 */
	if (stage == 0x10a && venus_single_cpu_panic &&
	    ((CONFIG_VENUS_EARLY_CHAINLOAD_C_STAGE >= 1040 &&
	      CONFIG_VENUS_EARLY_CHAINLOAD_C_STAGE <= 1044) ||
	     (CONFIG_VENUS_EARLY_CHAINLOAD_C_STAGE >= 1056 &&
	      CONFIG_VENUS_EARLY_CHAINLOAD_C_STAGE <= 1060)) &&
	    num_online_cpus() == 1 && raw_smp_processor_id() == 0) {
		venus_early_recovery = true;
		pr_emerg("VENUS_SINGLE_CPU_PANIC_CAPTURE armed before driver init\n");
	}
	venus_maybe_chainload(stage, detail);
#endif
	if (venus_ram_handed_off)
		return;
	/* A single aligned store commits stage plus its 16-bit complement. */
	__raw_writel((u32)detail, p + 32);
	__raw_writel((u32)(detail >> 32), p + 36);
	dsb(sy);
	__raw_writel((u32)stage | ((u32)(u16)~stage << 16), p + 28);
	dsb(sy);
#if defined(CONFIG_VENUS_EARLY_CHAINLOAD) && CONFIG_VENUS_EARLY_CHAINLOAD_C_STAGE > 0
	if (CONFIG_VENUS_EARLY_CHAINLOAD_C_STAGE == 254 && stage == 0x22)
		panic("VENUS_EARLY_CAPTURE_SELFTEST: deliberate panic after idmap removal");
#endif
}

void __ref venus_ramtrace_panic(void)
{
#if defined(CONFIG_VENUS_EARLY_CHAINLOAD) && CONFIG_VENUS_EARLY_CHAINLOAD_C_STAGE > 0
	if (!venus_early_recovery)
		return;
	venus_early_recovery = false;
	pr_emerg("VENUS_EARLY_PANIC ESR=%016llx FAR=%016llx ELR=%016llx\n",
		 read_sysreg(esr_el1), read_sysreg(far_el1), read_sysreg(elr_el1));
	venus_ramtrace_mark(0x300, read_sysreg(elr_el1));
#if IS_BUILTIN(CONFIG_QCOM_WDT_CORE)
	qcom_wdt_capture_panic_disable();
#endif
	venus_restore_capture_idmap();
	venus_write_capture_record(0x300, read_sysreg(elr_el1));
	venus_capture_early_console();
	venus_chainload_from_c();
#endif
}

void __init venus_ramtrace_map(void)
{
#if defined(CONFIG_VENUS_EARLY_CHAINLOAD) && CONFIG_VENUS_EARLY_CHAINLOAD_C_STAGE > 0
	venus_boot_t0sz = read_sysreg(tcr_el1) & TCR_T0SZ_MASK;
#endif
	__set_fixmap(FIX_VENUS_RAMTRACE, VENUS_PMSG_PA, __pgprot(PROT_NORMAL_NC));
	venus_ram_base = (void __iomem *)__fix_to_virt(FIX_VENUS_RAMTRACE);
#ifdef CONFIG_VENUS_EARLY_CHAINLOAD
	/* Keep the embedded rescue Image and its BSS out of memblock allocations. */
	memblock_reserve(__pa_symbol(_text) + 0x4000000, 0x4000000);
#endif
	venus_ramtrace_mark(0x20, 0);
}

void venus_ramtrace_handoff(phys_addr_t base, unsigned long size)
{
	if (base != 0xb9400000 || size != 0x200000)
		return;
	venus_ramtrace_mark(0x200, 0);
	/* Stop touching the pmsg header before ramoops assumes ownership. The
	 * console backend replays printk, including this cookie and milestone.
	 */
	venus_ram_handed_off = true;
	pr_emerg("VENUS_RAMTRACE cookie=20261124%08x entry-to-ramoops reached\n",
		 CONFIG_VENUS_EARLY_RAM_TRACE_COOKIE);
}

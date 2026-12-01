Xiaomi memory compatibility on Venus 6.18
=========================================

This kernel retains the native 6.18 VM, zsmalloc and ZRAM BIO implementation.
The Xiaomi policy layer uses real memcg ownership and statistics. Compiling
these interfaces does not configure a backing device or activate a worker.
Runtime results are recorded separately in the project device-test stages.

ROM capability detection
------------------------

The target ROM's system_perf_init and framework treat the existence of
zgroup_enable as support for the XRing zgroup backing-file protocol. That
protocol requires a /dev/zram-control character device, extent SET/GET ioctls,
file pinning and matching crypto/key handling. This kernel does not provide
that complete backend. The unbuilt zram_extm.c draft is not an enabled feature.

Consequently the private slot-accounting switch is named
memcg_tracking_enable. It defaults to 1 in CONFIG_XIAOMI_MEMCG_RECLAIM builds,
can be set to 0 or 1 before disksize initialization, and returns EBUSY after
initialization. Reset preserves the selected value. No zgroup_enable alias is
published. This allows the checked ROM to choose its existing ordinary loop
backing path instead of selecting an unavailable XRing control device.

This intentionally changes userspace capability detection: the checked
PerfInit will not enable the XRing xswapd workers, and framework XRing UFS
swap probes return unsupported. Internal ownership/accounting and the mctrl
controls remain available. MiMemcgVersion queries the cgroup memory controller
version and is independent of this capability. Do not describe this as full
UMMS or Xiaomi17 feature parity.

Backing-device selection
------------------------

The native backing_dev interface accepts an exclusively opened loop block
device or a dedicated GPT partition named zramwb. It rejects the ZRAM device
itself, arbitrary physical partitions and dm devices. A mounted ROM extension
such as mi_ext is not swap backing. An ordinary loop backing file remains
owned by userspace for the entire lifetime of the initialized ZRAM device;
reset/removal must precede detaching the loop or deleting its file.

No raw userdata extent mapping or XRing control-device ioctl is advertised.
When CONFIG_XIAOMI_MFZ is enabled, the real MFZ capability and capacity
reservation interface described below are available. The target PerfInit's
writeback_quota diagnostic refers to mfz_disk_quota, not the native flash-write
quota. The two quotas remain independent.

Readback ownership and progress
------------------------------

Every ordinary synchronous/asynchronous backing read and prefetch holds a
physical-block reference acquired while the corresponding slot is locked.
Ordinary reads snapshot block identity, compressed length, compressor priority
and huge-page state before dropping the lock. Completion uses that snapshot,
so prefetch or later recompression cannot substitute metadata for another
representation. Allocation failures return an error to the parent BIO.

Prefetch compare-and-commit checks both WB state and the expected block.
A submission reference and completion synchronize its stack controller with
the final callback. Cancellation never frees an in-flight request early.

Each ZRAM device owns a WQ_UNBOUND | WQ_HIGHPRI | WQ_MEM_RECLAIM readback queue.
It is allocated before device publication. Reset flushes it before taking
init_lock for write; post-processing holders keep the read side until their
BIOs and completion work finish. Final removal destroys the queue after
del_gendisk and the final reset. Creation failure paths release the queue.

Classic ExtM ABI
---------------

The target vold was checked directly:

* runExtMMark writes exactly all to /sys/block/zram0/idle.
* runExtMFlush writes idle COUNT IDLE_MIN, without a newline or trailing NUL.
* COUNT is the logical page count. The target has 4096-byte pages.
* IDLE_MIN counts explicit idle marks, not seconds since last access.
* stopExtMFlush sends SIGUSR1 to a child with a normal, nonfatal handler.

idle_stat emits ten space-separated counts and one newline. Bucket 1 counts
pages marked once; bucket 10 counts pages marked ten or more times. Counts
apply to resident, non-SAME, non-WB slots eligible under native 6.18 marking.
The counter saturates at ten. This preserves native eligibility rather than
copying the older donor's low-compression-benefit filtering.

Explicit sysfs idle marks advance the count. Internal group age scans may set
IDLE but do not manufacture an ExtM mark. Reads/writes, slot release and
successful backing transitions clear the count. Failed writes or failed
recompression preserve the original idle history. The four-bit field uses
absolute flag positions and fits in u32 flags for 4/16/64 KiB pages; compiler
checks guard the layout.

The supported extended syntax is::

    idle COUNT
    idle COUNT IDLE_MIN
    idle COUNT IDLE_MIN 0

With positional arguments IDLE_MIN defaults to 1 and accepts 0..10. COUNT=0
performs no I/O. The optional final value accepts 0, or 1 with CONFIG_XIAOMI_ANNO_WRITEBACK.
Value 1 selects only slots tagged as freeze-group pages when they entered
ZRAM. Without that option it returns EOPNOTSUPP. Values above 1 return
EINVAL. Native flash-write quota, backing capacity and cancellation apply
to every class.
Negative values, overflow, unknown or extra tokens, embedded NUL and mixed
positional/key-value syntax are rejected before any selection or I/O.

Bare idle and the documented native single-mode forms remain supported.
Native page_index/page_indexes lists, including mixed single/range lists,
remain supported. Unknown/trailing parameters and mode-plus-range mixtures
are rejected instead of silently ignoring some arguments. Repeated or
overlapping native ranges retain the existing redundant-selection behavior;
the classic ExtM scanner explicitly avoids duplicate PP slots.

COUNT is a hard per-command submission bound, separate from the native
writeback_limit flash-write quota. Failed BIOs consume the command allowance.
Eligibility is rechecked under the slot lock. SIGUSR1 or a fatal signal stops
new selection/submission at checked boundaries; already-submitted BIOs are
drained, accounted and released before returning EINTR. A hardware I/O wait
is not an absolute wall-clock cancellation deadline.

Memcg ownership and policy
--------------------------

CONFIG_XIAOMI_MEMCG_RECLAIM allocates its private state after the existing
mem_cgroup variable allocation, without moving public structure members.
Tracked swap slots own a CSS reference until release; the charged source
page supplies the owner. Recompression preserves the owner and updates the
stored byte count. RAM/backing transitions update the real accounting tier.

Both legacy and unified memory controllers register independent cftype arrays.
Controls include mctrl.name/score/comp_ratio/refault_ratio/stat; WRITEBACK
builds also provide mctrl.wb_ratio and xswapd.swapin/swapout/quota. Root
xswapd.enable/umrenable/stop_swap/stat and scoped reclaim use the existing
kernel implementation. Backend presence does not enable the automatic worker.

The current group-writeback implementation reuses native ZRAM slot/BIO
post-processing. Its cancellation checks and per-command deadlines apply
between operations, not as a forced cancellation of outstanding device I/O.
swapin restores backing data into ZRAM rather than directly into a process.
Policy parameters, accounting and queueing behavior are implemented in
mm/mi_memcg_policy.c and drivers/block/zram/zram_group_io.c.

Anonymous writeback classification
----------------------------------

CONFIG_XIAOMI_ANNO_WRITEBACK exposes memory.anno_writeback_control (0 normal,
1 protected, 2 freeze), and the legacy nonzero-write aliases
memory.anno_writeback_protected and memory.anno_writeback_enable. Root writes
are rejected, and the control value can be reset to 0. Legacy zero writes
are no-ops. This follows the class ABI described by the 0047/0048 patches in
OneFeiFan/gki-kernel-5.10-xiaomi-pad6max commit
7737c7f646063a874016b6fc04828d89befff904, which reference Xiaomi bixi-v-oss.

The class is sampled from the real swap-cache folio owner when a slot is
written, even if optional memcg ownership accounting is disabled. It remains
attached to that slot through recompression, backing writeback and prefetch,
and is cleared when the slot is freed. Changing a cgroup policy affects new
slots, not already-swapped pages. All native and group writeback scanners
and the final submission path reject protected slots, including cache reuse.
The new read-only ZRAM anno_writeback_stat exposes live counts of tagged
protected/freeze slots; it is not an MFZ capability probe.

MFZ backing reservation and statistics
--------------------------------------

CONFIG_XIAOMI_MFZ implements the core MFZ ABI over the native 6.18 block
reference lifecycle. mfz_enable defaults to one and enables the capacity
reservation; mfz_disk_quota is the number of logical backing pages reserved
for freeze-class data. A quota greater than backing capacity is rejected.
Ordinary allocations may use at most capacity minus quota pages. Freeze
allocations may use the remaining free space, including the reserve. A quota
change does not evict already allocated blocks. The native flash-write quota
and explicit request limits still apply to all classes. Disabling MFZ
reservation does not disable the separate anno_writeback protection policy.

The backing allocation lock serializes the physical allocation bitmap,
class bitmap, last-reference release and reservation changes. The class
remains valid through in-flight BIOs and cached backing references. Fresh
slot writes and recompression invalidate old cached backing representations.
The resident-byte and ten idle-bucket counters track actual freeze-class
slots. bd_stat retains its original first three 4-KiB-unit columns and
appends freeze-class allocated blocks, backing reads and successful writes.
The fourth column includes held physical references rather than only logical
slots. mfz_compr_data_size reports resident bytes, and mfz_idle_stat reports
ten mark-count buckets. Reset clears reservation and all backing statistics;
the enable setting is retained on the same device.

An ordinary loop backing device is still required. Isolated on-device
writeback tests exercised a 32-page ordinary cap, reserved freeze allocation,
reservation disable, protection, read/write accounting, byte checksums and
cleanup. Automatic ROM quota configuration and long-running MFZ/ExtM service
behavior require separate end-to-end validation. This is not full parity with
Xiaomi's proprietary firmware, XRing zgroup, or extent-mapping features.

Evidence and limits
-------------------

The classic mark-count and legacy argument contract was compared with MiCode
bixi-v-oss commit 56295df675b9 and the older spinel-v-oss implementation.
The official Xiaomi17 popsicle ZRAM source checked for this project does not
contain these MFZ/zgroup extensions. This is a compatibility implementation
on native 6.18, not a wholesale Xiaomi17 algorithm transplant.

Target-ROM binaries and annotated disassembly are archived with SHA256 values
in the project's reference/consumer-analysis.md and its consumer-analysis
directory. Runtime observations, production-function fixtures and independent
file-backed test-device data verification are separate evidence. Boot success
alone does not prove automatic ExtM service operation, long-term flash wear,
all memory-pressure paths or all per-memcg prefetch races.

Multi-device group I/O
---------------------

A memory cgroup can own swap slots on multiple ZRAM devices. Group
writeback and prefetch now continue past an eligible device with no
matching slots, accumulate the actual transferred bytes, and scan each
remaining device with the residual request. A busy device does not block
an independent device; if bytes remain outstanding, contention is
reported with EAGAIN. Fatal scan/I/O errors retain completed-byte
accounting. Sparse scans yield periodically without the slot lock.

OCTVM memory/swap state
----------------------

CONFIG_XIAOMI_OCTVM_MEMSW_STATE restores the legacy misc device named
xiaomi_memsw_state. The original Xiaomi interface is documented by
drivers/staging/android/memsw_state.{c,h} in the GPL sdm845 tree at
87e0a6c85f02d734dd3970e67b27782a268a45c5; the current ROM's
liboctvm_drv.so confirms the same LP64 ioctl numbers and 40-byte event.
The 0xae11..0xae16 commands pass pointers for get/set memory and swap
thresholds and per-reader protocol version. Thresholds are global KiB;
zero disables the corresponding channel. Read and poll are level
triggered and the event carries live counters. Native padding is zeroed;
ILP32 receives its 20-byte layout. Read-only open is restricted by the
device group or CAP_SYS_ADMIN, in addition to normal DAC/SELinux rules.
The legacy free-memory metric is free pages above reserves plus file
pages excluding swapcache; it is not MemAvailable. Underflow/overflow
are saturated. The driver only reports pressure, never performs reclaim
or freezes tasks. Deferrable freezable work samples every 500 ms while
readers and nonzero thresholds exist; the last close disarms it.

The old OCTVM freezer requires a genuine legacy freezer mount, not
aliases for v2 files. A separate v1 freezer test mount successfully
froze and thawed an isolated child while the existing v2 freezer
remained present. ROM init must set up its separate mount before mcd
initialization; do not mount tmpfs over /sys/fs/cgroup. The existing
system_ext file init.milletmonitor.rc contains such a legacy tmpfs
overlay under its millet property trigger. The ROM-side fix is separate
from this kernel tree. MFZ automatic activation likewise remains
userspace policy: the examined ExtendMImpl and MemoryFreezeStubImpl
use persist.sys.mfz.enable and cloud control. Do not force an arbitrary
production backing reservation from the kernel.

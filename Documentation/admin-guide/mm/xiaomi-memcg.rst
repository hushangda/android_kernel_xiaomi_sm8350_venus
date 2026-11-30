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

No raw userdata extent mapping, XRing control-device ioctl, MFZ capability
or MFZ quota interface is advertised. The target PerfInit's misleading
writeback_quota diagnostic actually refers to mfz_disk_quota. Adding a fake
mfz_enable node would change framework capability detection.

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
performs no I/O. The optional final value must be zero: nonzero MFZ-only
selection returns EOPNOTSUPP because MFZ classification is not implemented.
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

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run the Venus GPU ioctl implementation against deterministic KGSL snapshots."""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[4]
driver = (ROOT / "drivers/gpu/msm/kgsl_powerinsight.c").read_text()
handlers = driver[driver.index("static_assert("):
                  driver.index("static const struct file_operations")]

fixture = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "venus_powerinsight.h"

typedef uint64_t u64;
typedef uint8_t u8;
#define __user
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define max(x, y) ((x) > (y) ? (x) : (y))
#define DEFINE_MUTEX(n) int n
#define mutex_lock(p) assert((*p)++ == 0)
#define mutex_unlock(p) assert(--(*p) == 0)
#define get_user(x, p) ((p) ? ((x) = *(p), 0) : -EFAULT)
#define copy_to_user(p, src, n) ((p) ? (memcpy(p, src, n), 0) : (n))
struct file;
struct miscdevice { void *parent; };
struct kgsl_gpu_freq_stat { unsigned int freq; u64 active_time, idle_time; };
static struct kgsl_gpu_freq_stat hw[2] = {
	{840000000, 40, 60}, {315000000, 120, 80},
};
static int sample_error;
static int kgsl_gpu_stat(struct kgsl_gpu_freq_stat *stats, unsigned int n)
{
	assert(n >= ARRAY_SIZE(hw));
	memcpy(stats, hw, sizeof(hw));
	return sample_error;
}
"""

cases = r"""
int main(void)
{
	struct powerinsight_gpu_stats out;
	unsigned long dst = (unsigned long)&out;
	u8 on = 1, off = 0, bad = 2;

	static_assert(IOC_GPU_ENABLE == 0x40040001);
	static_assert(IOC_GPU_INFO_GET == 0x81e40002);
	assert(powerinsight_ioctl(NULL, IOC_GPU_INFO_GET, dst) == -ENODEV);
	powerinsight.parent = &out;
	assert(powerinsight_ioctl(NULL, IOC_GPU_INFO_GET, dst) == -EOPNOTSUPP);
	assert(powerinsight_ioctl(NULL, IOC_GPU_ENABLE, (unsigned long)&bad) == -EFAULT);
	assert(!powerinsight_ioctl(NULL, IOC_GPU_ENABLE, (unsigned long)&on));
	assert(!powerinsight_ioctl(NULL, IOC_GPU_INFO_GET, dst));
	assert(out.num == 2 && out.array[0].freq == 840000000);
	assert(out.array[0].run_time == 40 && out.array[0].idle_time == 60);
	assert(out.array[1].run_time == 120 && out.array[1].idle_time == 80);

	hw[0].active_time += 10;
	hw[0].idle_time += 15;
	sample_error = -EIO;
	assert(powerinsight_ioctl(NULL, IOC_GPU_INFO_GET, dst) == -EIO);
	sample_error = 0;
	assert(powerinsight_ioctl(NULL, IOC_GPU_INFO_GET, 0) == -EFAULT);
	assert(!powerinsight_ioctl(NULL, IOC_GPU_ENABLE, (unsigned long)&on));
	assert(!powerinsight_ioctl(NULL, IOC_GPU_INFO_GET, dst));
	assert(out.num == 1 && out.array[0].run_time == 10 && out.array[0].idle_time == 15);

	hw[0].idle_time -= 1;
	assert(!powerinsight_ioctl(NULL, IOC_GPU_INFO_GET, dst) && out.num == 0);
	hw[0].idle_time += 1;
	assert(!powerinsight_ioctl(NULL, IOC_GPU_INFO_GET, dst) && out.num == 0);

	assert(!powerinsight_ioctl(NULL, IOC_GPU_ENABLE, (unsigned long)&off));
	assert(powerinsight_ioctl(NULL, IOC_GPU_INFO_GET, dst) == -EOPNOTSUPP);
	assert(!powerinsight_ioctl(NULL, IOC_GPU_ENABLE, (unsigned long)&on));
	assert(!powerinsight_ioctl(NULL, IOC_GPU_INFO_GET, dst));
	assert(out.num == 2 && out.array[0].run_time == 50 && out.array[0].idle_time == 75);
}
"""

with tempfile.TemporaryDirectory(prefix="venus-powerinsight-") as directory:
    test = Path(directory) / "powerinsight"
    source = test.with_suffix(".c")
    source.write_text(fixture + handlers + cases)
    subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Werror",
                    "-iquote", str(ROOT / "include/uapi/linux"), str(source),
                    "-o", str(test)], check=True)
    subprocess.run([str(test)], check=True)

print("PASS GPU ioctl layout, first and delta samples, retry, idle correction and re-enable")

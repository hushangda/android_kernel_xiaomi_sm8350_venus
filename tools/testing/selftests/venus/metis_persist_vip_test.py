#!/usr/bin/env python3
"""Exercise the kernel's Metis PID registry and WALT priority selection on host."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[4]
walt = root / "kernel/sched/walt"
controls = (walt / "metis.c").read_text()
controls = re.sub(r"^#include.*$", "", controls, flags=re.MULTILINE)
controls = controls[:controls.index("static const struct kernel_param_ops")]
cfs = (walt / "walt_cfs.c").read_text()
priority = cfs[cfs.index("int walt_get_mvp_task_prio("):]
priority = priority[:priority.index("\n}") + 2]

preamble = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))
#define WALT_RTG_MVP 0
#define WALT_BINDER_MVP 1
#define WALT_NOT_MVP (-1)
#define WALT_LL_PIPE_MVP 3
#define WALT_TASK_BOOST_MVP 2
#define TASK_BOOST_STRICT_MAX 4
#define WALT_INIT 0
#define WALT_METIS_PERSIST_VIP 1
#define PF_EXITING 1
#define PF_KTHREAD 2
#define PIDTYPE_PID 0
#define CAP_SYS_NICE 0
#define IS_ENABLED(x) 1
#define READ_ONCE(x) (x)

struct walt_task_struct { int flags, mvp_prio, mvp_list; };
static const int fair_sched_class, rt_sched_class, ext_sched_class;
#define TASK_NEW 4
struct task_struct {
    const int *sched_class;
    int __state;
    struct walt_task_struct wts;
    struct { bool sched_delayed; } se;
    int flags, binding, refs;
    bool queued;
};
struct pid { int nr, refs; bool live; struct task_struct task; };
struct rq_flags { int unused; };
struct rq { int unused; };
struct kernel_param { int unused; };
static struct pid tasks[16];
static struct rq runq;
static bool admin = true, deny, walt_disabled;
static struct task_struct *find_get_task_by_vpid(int nr) {
    for (int i = 0; i < 16; ++i) if (tasks[i].live && tasks[i].nr == nr) {
        tasks[i].task.refs++; return &tasks[i].task;
    }
    return NULL;
}
static void get_task_struct(struct task_struct *p) { p->refs++; }
static void put_task_struct(struct task_struct *p) { assert(p->refs-- > 0); }
static int task_pid_vnr(struct task_struct *p) {
    for (int i = 0; i < 16; ++i) if (&tasks[i].task == p && tasks[i].live)
        return tasks[i].nr;
    return 0;
}
#define DEFINE_RAW_SPINLOCK(x) int x
#define raw_spin_lock(l) do { assert(!*(l)); *(l) = 1; } while (0)
#define raw_spin_unlock(l) do { assert(*(l)); *(l) = 0; } while (0)
#define raw_spin_lock_irqsave(l, f) raw_spin_lock(l)
#define raw_spin_unlock_irqrestore(l, f) raw_spin_unlock(l)
#define lockdep_assert_held(l) assert(*(l))
static int kstrtoint(const char *s, int base, int *out) {
    char *end; long v = strtol(s, &end, base);
    if (*end || end == s || v > 0x7fffffffL) return -EINVAL;
    *out = v; return 0;
}
#define sysfs_emit_at(buf, off, ...) snprintf((buf) + (off), 4096 - (off), __VA_ARGS__)
#define task_walt(p) (&(p)->wts)
static int caller_uid = 1000;
static struct task_struct *current;
#define current_euid() caller_uid
#define GLOBAL_ROOT_UID 0
#define uid_eq(a, b) ((a) == (b))
#define capable(c) (admin)
#define security_task_setscheduler(p) (deny ? -EACCES : 0)
#define walt_flag_test(p, i) (!!((p)->wts.flags & (1 << (i))))
static void walt_flag_set(struct task_struct *p, int i, bool yes) {
    if (yes) p->wts.flags |= 1 << i; else p->wts.flags &= ~(1 << i);
}
#define task_rq_lock(p, rf) (&runq)
#define task_rq_unlock(rq, p, rf) ((void)0)
#define walt_fair_task(p) (true)
#define task_on_rq_queued(p) ((p)->queued)
#define walt_procfs_low_latency_task(p) (false)
#define walt_pipeline_low_latency_task(p) (false)
#define per_task_boost(p) (0)
#define walt_binder_low_latency_task(p) ((p)->binding)
#define task_rtg_high_prio(p) (false)
#define list_empty(list) (!*(list))
#define update_rq_clock(rq) ((void)0)
#define resched_curr(rq) ((void)0)
int walt_get_mvp_task_prio(struct task_struct *);
static void walt_cfs_deactivate_mvp_task(struct rq *rq, struct task_struct *p) {
    assert(p->wts.mvp_list); p->wts.mvp_list = 0; p->wts.mvp_prio = WALT_NOT_MVP;
}
static void walt_cfs_enqueue_task(struct rq *rq, struct task_struct *p) {
    assert(!p->wts.mvp_list); p->wts.mvp_prio = walt_get_mvp_task_prio(p);
    p->wts.mvp_list = p->wts.mvp_prio != WALT_NOT_MVP;
}
"""
checks = r"""
int main(void) {
    char buf[4096], id[32];
    for (int i = 0; i < 16; ++i) {
        tasks[i].nr = i + 100; tasks[i].live = true;
        tasks[i].task.queued = true; tasks[i].task.sched_class = &fair_sched_class;
        tasks[i].task.wts.mvp_prio = WALT_NOT_MVP;
        walt_flag_set(&tasks[i].task, WALT_INIT, true);
    }
    assert(add_vip("no", NULL) == -EINVAL);
    assert(add_vip("0", NULL) == -EINVAL);
    assert(add_vip("555", NULL) == -ESRCH);
    admin = false; assert(add_vip("100", NULL) == -EPERM);
    current = &tasks[0].task; assert(add_vip("100", NULL) == -EPERM);
    caller_uid = 0;
    assert(add_vip("100", NULL) == 0);
    assert(clear_vip("100", NULL) == 0);
    assert(add_vip("101", NULL) == -EPERM);
    admin = true; current = NULL; caller_uid = 1000;
    deny = true; assert(add_vip("100", NULL) == -EACCES); deny = false;
    walt_disabled = true; assert(add_vip("100", NULL) == -EAGAIN); walt_disabled = false;
    tasks[0].task.flags = PF_KTHREAD; assert(add_vip("100", NULL) == -EPERM);
    tasks[0].task.flags = PF_EXITING; assert(add_vip("100", NULL) == -ESRCH);
    tasks[0].task.flags = 0;
    assert(show_vips(buf, NULL) == 6 && !strcmp(buf, "empty\n"));
    for (int i = 0; i < 8; ++i) {
        snprintf(id, sizeof(id), "%d", i + 100);
        assert(add_vip(id, NULL) == 0);
        assert(tasks[i].task.wts.mvp_prio == WALT_RTG_MVP);
    }
    assert(add_vip("101", NULL) == -EEXIST);
    assert(add_vip("108", NULL) == -ENOSPC);
    show_vips(buf, NULL);
    assert(!strcmp(buf, "100 101 102 103 104 105 106 107\n"));
    /* A non-leader exec changes its TID but registration follows the task. */
    tasks[0].nr = 222;
    show_vips(buf, NULL);
    assert(!strncmp(buf, "222 ", 4));
    metis_persist_task_dead(&tasks[0].task);
    assert(tasks[0].task.refs == 0);
    tasks[0].live = false; tasks[8].nr = 100;
    assert(!walt_flag_test(&tasks[8].task, WALT_METIS_PERSIST_VIP));
    assert(add_vip("100", NULL) == 0 && tasks[0].refs == 0);
    tasks[8].task.binding = true;
    assert(clear_vip("100", NULL) == 0);
    assert(tasks[8].task.wts.mvp_prio == WALT_BINDER_MVP);
    assert(clear_vip("100", NULL) == 0);
    for (int i = 1; i < 8; ++i) {
        snprintf(id, sizeof(id), "%d", i + 100);
        assert(clear_vip(id, NULL) == 0);
        assert(tasks[i].task.wts.mvp_prio == WALT_NOT_MVP);
    }
    tasks[9].task.__state = TASK_NEW;
    assert(add_vip("109", NULL) == -EAGAIN);
    tasks[9].task.__state = 0;
    tasks[9].task.sched_class = &rt_sched_class;
    assert(add_vip("109", NULL) == 0);
    assert(walt_get_mvp_task_prio(&tasks[9].task) == WALT_NOT_MVP);
    tasks[9].task.sched_class = &ext_sched_class;
    assert(walt_get_mvp_task_prio(&tasks[9].task) == WALT_NOT_MVP);
    tasks[9].task.sched_class = &fair_sched_class;
    assert(walt_get_mvp_task_prio(&tasks[9].task) == WALT_RTG_MVP);
    metis_persist_task_dead(&tasks[9].task);
    assert(clear_vip("109", NULL) == 0);
    for (int i = 0; i < 16; ++i) assert(!tasks[i].task.refs);
    assert(show_vips(buf, NULL) == 6 && !strcmp(buf, "empty\n"));
    return 0;
}
"""

with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "test.c"
    path.write_text(preamble + priority + "\n" + controls + checks)
    binary = path.with_suffix("")
    subprocess.run(["cc", "-std=gnu11", "-Werror", str(path), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("PASS Metis persistent VIP admission, WALT priority, removal, PID reuse and permissions")

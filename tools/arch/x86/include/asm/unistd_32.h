/* SPDX-License-Identifier: GPL-2.0 */
/* Keep the host syscall table; the definitions below are fallbacks. */
#include_next <asm/unistd_32.h>
#ifndef __NR_perf_event_open
# define __NR_perf_event_open 336
#endif
#ifndef __NR_futex
# define __NR_futex 240
#endif
#ifndef __NR_gettid
# define __NR_gettid 224
#endif
#ifndef __NR_getcpu
# define __NR_getcpu 318
#endif
#ifndef __NR_setns
# define __NR_setns 346
#endif

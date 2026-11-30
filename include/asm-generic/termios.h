/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_GENERIC_TERMIOS_H
#define _ASM_GENERIC_TERMIOS_H

/* Linux 6.1 moved termio/termios user copying into tty core and
 * linux/termios_internal.h. Keep the generated asm/termios.h path, but
 * don't redeclare the obsolete 5.4 inline conversion helpers or the
 * INIT_C_CC macro, which conflict with the new API. */
#include <uapi/asm-generic/termios.h>

#endif /* _ASM_GENERIC_TERMIOS_H */

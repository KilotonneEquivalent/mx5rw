#ifndef NC_SBL_VECTORS_H
#define NC_SBL_VECTORS_H

#include <stdint.h>

/* Build the 256-entry RAM vector table (once) and point VBR at it, so no
 * exception taken during erase/program fetches from the flash being erased (HM
 * §23.8.2). Re-call it after every SCO download: the download itself needs
 * VBR = 0 (flash.c set_vbr0), and this restores the RAM table. Implemented in
 * sbl.c; the stubs are vectors.S. */
void vectors_install(void);

/* Called from vectors.S for every exception. Records it in the black box;
 * returns for NMI and masked-interrupt vectors, halts with `7F 36 67 <vec>
 * <pc23..0>` for CPU exceptions (vectors 4..63 except NMI). */
void sbl_exception(uint32_t vec, uint32_t pc);

#endif /* NC_SBL_VECTORS_H */

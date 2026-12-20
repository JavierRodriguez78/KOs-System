#ifndef KOS_USER_ENTROPY_TEST_H
#define KOS_USER_ENTROPY_TEST_H

/* Exists only in KOS_ENTROPY_TEST kernel images. The production entropy
   syscall never consults this selector or its private fixture source. */
#define KOS_SC_TEST_ENTROPY 0x7f30u

#endif

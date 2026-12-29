/* Only force-included by the freestanding Linux host regression.
 * __kcc__ suppresses the production int 0x83 inline syscall wrapper. */
int kos_user_syscall3(unsigned selector,unsigned a,unsigned b,unsigned c);

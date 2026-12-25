/* The Tailcat helper program, or nothing in a build without TAILCAT_HELPER. */
    .section .rodata, "a", %progbits
    .globl tr_tailcat_helper, tr_tailcat_helper_size
    .balign 8
tr_tailcat_helper_size:
    .quad 1f - tr_tailcat_helper
tr_tailcat_helper:
#ifdef TAILCAT_HELPER
    .incbin TAILCAT_HELPER
#endif
1:
    .section .note.GNU-stack, "", %progbits

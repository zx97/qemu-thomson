; M0 smoke test: loads, stores, flags, conditional branch.
; Data addresses $E0-$E2 are inside the direct page (DP=0) and outside
; this program, so the code is not overwritten.
;
;   qemu-system-6809 -M thomson-6809 -kernel smoke.bin
        ORG     $0000
        LDA     #$12
        STA     $E0
        LDB     #$34
        STB     $E1
        LDD     #$ABCD
        STD     $E2
        CLRA
        INCA
        DECA
        CMPA    #0
        BNE     fail
        LDA     #$AA
        SWI
        NOP
fail    LDA     #$FF
        SWI

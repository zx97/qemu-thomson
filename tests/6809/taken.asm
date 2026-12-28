; M0 branch test: BEQ taken.
        ORG     $0000
        LDA     #0
        INCA                 ; A=1
        DECA                 ; A=0, Z=1
        BEQ     taken
        LDA     #$33         ; skipped
        BRA     done         ; skipped
taken   LDA     #$44
done    SWI

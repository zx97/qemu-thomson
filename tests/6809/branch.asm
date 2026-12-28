; M0 branch test: BEQ not taken, BRA taken, JMP.
        ORG     $0000
        LDA     #0
        INCA                 ; A=1, Z=0
        BEQ     over         ; not taken
        LDA     #$11
        BRA     over
        LDA     #$22         ; skipped
over    INCA                 ; A=$12
        DECA                 ; A=$11
        JMP     done
        LDA     #$33         ; skipped
done    SWI

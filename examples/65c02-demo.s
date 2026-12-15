; Assemble with: ca65 65c02-demo.s -o 65c02-demo.o
.setcpu "65C02"
.export demo

.zeropage
flags:  .res 1

.macro clear_flag
    rmb0 flags
.endmacro

.code
.proc demo
    stz flags           ; Clear the zero-page flags byte.
    lda #$2A            ; Hexadecimal immediate
    ldx #%00000100      ; Binary immediate
    phx
    smb0 flags
    bbr0 flags, @finish
    clear_flag          ; Clear bit 0 before returning.
    bra @finish
@finish:
    plx
    clc
    adc #10             ; Decimal immediate
    rts
.endproc

.rodata
banner: .asciiz "65C02 ; still inside the string"
letter: .byte 'A'

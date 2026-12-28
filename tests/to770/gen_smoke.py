#!/usr/bin/env python3
"""Assemble the TO7/70 M1 smoke ROM (4K at $F000)."""

from pathlib import Path

code = bytearray()
labels = {}
fixups = []


def emit(*bs):
    code.extend(bs)


def label(name):
    labels[name] = len(code)


def branch(op, target):
    fixups.append((len(code) + 1, target))
    emit(op, 0)


# --- base RAM ---
emit(0x86, 0x5A)          # LDA #$5A
emit(0xB7, 0x60, 0x00)    # STA $6000
emit(0xB1, 0x60, 0x00)    # CMPA $6000
branch(0x26, "fail")      # BNE fail

# --- banked RAM (bank 0) ---
emit(0x86, 0xA5)          # LDA #$A5
emit(0xB7, 0xA0, 0x00)    # STA $A000
emit(0xB1, 0xA0, 0x00)    # CMPA $A000
branch(0x26, "fail")

# --- video shape plane ---
emit(0x86, 0x11)          # LDA #$11  (PRC bit0=1: shape)
emit(0xB7, 0xE7, 0xC3)    # STA $E7C3
emit(0x86, 0x3C)          # LDA #$3C
emit(0xB7, 0x40, 0x00)    # STA $4000
emit(0xB6, 0x40, 0x00)    # LDA $4000
emit(0x81, 0x3C)          # CMPA #$3C
branch(0x26, "fail")

# --- video colour plane ---
emit(0x86, 0x10)          # LDA #$10  (PRC bit0=0: colour)
emit(0xB7, 0xE7, 0xC3)    # STA $E7C3
emit(0x86, 0x0F)          # LDA #$0F
emit(0xB7, 0x40, 0x00)    # STA $4000
emit(0xB6, 0x40, 0x00)    # LDA $4000
emit(0x81, 0x0F)          # CMPA #$0F
branch(0x26, "fail")

# --- PIA 6821 #0 port A ---
emit(0x86, 0x04)          # LDA #$04  (CRA bit2: DDR access)
emit(0xB7, 0xE7, 0xCA)    # STA $E7CA  (CRA)
emit(0x86, 0xFF)          # LDA #$FF
emit(0xB7, 0xE7, 0xC8)    # STA $E7C8  (DDRA)
emit(0x86, 0x00)          # LDA #$00
emit(0xB7, 0xE7, 0xCA)    # STA $E7CA  (data access)
emit(0x86, 0x5A)          # LDA #$5A
emit(0xB7, 0xE7, 0xC8)    # STA $E7C8  (ORA)
emit(0xB6, 0xE7, 0xC8)    # LDA $E7C8
emit(0x81, 0x5A)          # CMPA #$5A
branch(0x26, "fail")

# --- MC6846 DDRC / PRC ---
emit(0x86, 0xFF)          # LDA #$FF
emit(0xB7, 0xE7, 0xC2)    # STA $E7C2  (DDRC)
emit(0x86, 0x01)          # LDA #$01
emit(0xB7, 0xE7, 0xC3)    # STA $E7C3  (PRC)
emit(0xB6, 0xE7, 0xC3)    # LDA $E7C3
emit(0x81, 0x01)          # CMPA #$01
branch(0x26, "fail")

# --- pass ---
emit(0x86, 0x00)          # LDA #$00
emit(0x01)                # exit(0)
label("fail")
emit(0x86, 0x01)          # LDA #$01
emit(0x14)                # exit(1): undefined page-0 opcode

for pos, target in fixups:
    code[pos] = (labels[target] - (pos + 1)) & 0xFF

rom = bytearray([0xFF] * 0x1000)
rom[:len(code)] = code
rom[0xFFE] = 0xF0
rom[0xFFF] = 0x00

out = Path(__file__).resolve().parent / "smoke.rom"
out.write_bytes(rom)
print(f"wrote {out} ({len(code)} code bytes)")

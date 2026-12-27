# Winbond W25Q128JV-style 16 MiB quad SPI NOR flash as a scripted peer for a multi-bit SPI host (Apollo4 MSPI).
#
# Wiring: a slot of an `SPI.SPIMultiplexer` driven by the host's chip-select output; a select edge ends the command.
# The host sends the instruction, address, dummy bytes and data as one byte stream; the dummy byte count the host
# sends is clocks * data lines / 8, so the table below holds each read opcode's dummy bytes at its line width.
#
# Modelled: READ 03, FAST READ 0B (1 dummy byte), DUAL OUT 3B (2), QUAD OUT 6B (4), QUAD IO EB (3: 6 clocks on 4 lines),
# PP 02 and QUAD PP 32 (AND into the 256-byte page, wrapping inside it), SE 20 / BE 52 / D8, CE C7 / 60, WREN 06, WRDI 04,
# RDSR 05, RDSR2 35, WRSR 01 (SR1 then SR2; QE is SR2 bit 1), RDID 9F (EF 40 18). Program and erase need WEL and clear it.
# MODELED SIMPLIFICATION: program and erase finish at the select edge (WIP never reads 1); the datasheet's tPP/tSE are
# not enforced. Quad opcodes work whether or not QE is set. Not modelled: SFDP, security registers, block protection,
# 4-byte addressing, continuous read mode bits.
SIZE = 16 * 1024 * 1024
JEDEC = (0xEF, 0x40, 0x18)
ERASE = {0x20: 4096, 0x52: 32768, 0xD8: 65536}
READS = {0x03: 0, 0x0B: 1, 0x3B: 2, 0x6B: 4, 0xEB: 3}


class Slave:
    def __init__(self, ctx):
        self.ctx = ctx
        # W25Q64JW-IQ as wired in Loop0 firmware/boards/loop0/loop0/loop0.dts.
        jw = (getattr(ctx, "config", None) or {}).get("model") == "W25Q64JW-IQ"
        self.jedec = (0xEF, 0x60, 0x17) if jw else JEDEC
        self.size = 8 * 1024 * 1024 if jw else SIZE
        self.mem = bytearray(b"\xff" * self.size)
        self.wel = False
        self.sr = [0, 0]
        self.on_select()

    def on_select(self):
        self.cmd = None
        self.n = 0
        self.addr = 0

    def on_finish(self):
        pass

    def on_deselect(self):
        c = self.cmd
        if c in ERASE and self.n >= 3 and self.wel:
            size = ERASE[c]
            base = self.addr & ~(size - 1) & (self.size - 1)
            self.mem[base:base + size] = b"\xff" * size
            self.wel = False
        elif c in (0x60, 0xC7) and self.wel:
            self.mem[:] = b"\xff" * self.size
            self.wel = False
        elif c in (0x02, 0x32) and self.n > 3:
            self.wel = False
        elif c == 0x01 and self.wel and self.n >= 1:
            self.wel = False
        self.on_select()

    def on_transmit(self, b):
        if self.cmd is None:
            self.cmd = b
            if b == 0x06:
                self.wel = True
            elif b == 0x04:
                self.wel = False
            return 0xFF
        i = self.n
        self.n += 1
        c = self.cmd
        if c == 0x9F:
            return self.jedec[i] if i < 3 else 0xFF
        if c == 0x05:
            return 0x02 if self.wel else 0x00
        if c == 0x35:
            return self.sr[1]
        if c == 0x01:
            if self.wel and i < 2:
                self.sr[i] = b
            return 0xFF
        if c in READS or c in (0x02, 0x32) or c in ERASE:
            if i < 3:
                self.addr = (self.addr << 8) | b
                return 0xFF
            j = i - 3
            if c in READS:
                if j < READS[c]:
                    return 0xFF
                return self.mem[(self.addr + j - READS[c]) % self.size]
            if c in (0x02, 0x32) and self.wel:
                page = self.addr & ~0xFF
                a = page | ((self.addr + j) & 0xFF)
                self.mem[a % self.size] &= b
        return 0xFF

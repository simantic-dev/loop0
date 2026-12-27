"""One simulated SPI link. The controller CPU owns every packet in the return queue."""
from collections import deque
import sys
import types

# Pyrite loads each end as a separate Python script in the same interpreter.
wire = sys.modules.setdefault("_loop0_spi", types.ModuleType("_loop0_spi"))
if not hasattr(wire, "session"):
    wire.session = 0
    wire.enabled = wire.ready = False
    wire.to_controller = deque()
    wire.to_host = deque()


class Peripheral:
    """Controller's virtual packet port, matching the registers in controller/main.c."""
    def __init__(self, ctx):
        self.ctx = ctx
        self.tx = bytearray()
        self.rx = deque()

    def on_access(self, req):
        if req.is_init:
            self.rx.clear()
            self.tx.clear()
            return
        if req.is_read:
            if req.offset == 0:
                req.value = wire.session if wire.enabled else 0
            elif req.offset == 8:
                if not self.rx and wire.to_controller:
                    self.rx.extend(wire.to_controller.popleft())
                req.value = len(self.rx)
            elif req.offset == 12:
                req.value = self.rx.popleft()
            else:
                raise ValueError("Unexpected mailbox read")
        elif req.is_write:
            if req.offset == 4:
                wire.ready = wire.enabled and req.value == wire.session
            elif req.offset == 12:
                self.tx.append(req.value)
            elif req.offset == 16 and req.value == len(self.tx):
                if wire.ready:
                    wire.to_host.append(bytes(self.tx))
                self.tx.clear()
            else:
                raise ValueError("Invalid mailbox write")


class Slave:
    """Apollo IOM4 port. CS frames the command, LE16 handshake and payload."""
    def __init__(self, ctx):
        self.ctx = ctx
        self.irq = False
        ctx.schedule_periodic(100)

    def on_gpio(self, line, high):
        if line == 1 and wire.enabled != high:
            wire.enabled = high
            wire.session += 1
            wire.ready = False
            wire.to_controller.clear()
            wire.to_host.clear()
            self.on_timer()

    def on_timer(self):
        if self.irq != bool(wire.to_host):
            self.irq = bool(wire.to_host)
            self.ctx.gpio(0).set(self.irq)

    def on_select(self):
        self.frame = bytearray()
        self.reply = b""

    def on_transmit(self, byte):
        index = len(self.frame)
        self.frame.append(byte)
        if index == 0:
            if byte == 0x80:
                self.reply = b"\x68\xa8" if wire.ready and len(wire.to_controller) < 8 else bytes(2)
            elif byte == 4:
                message = wire.to_host[0] if wire.to_host else b""
                self.reply = len(message).to_bytes(2, "little") + message
            else:
                raise ValueError(f"Invalid SPI command {byte:#x}")
        elif index <= len(self.reply):
            return self.reply[index - 1]
        return 0

    def on_deselect(self):
        if len(self.frame) <= 3:
            return
        if self.frame[0] == 0x80 and self.reply == b"\x68\xa8":
            wire.to_controller.append(bytes(self.frame[3:]))
        elif self.frame[0] == 4 and len(self.frame) == 1 + len(self.reply):
            wire.to_host.popleft()
            self.irq = False
            self.ctx.gpio(0).set(False)
        else:
            raise ValueError("Invalid SPI packet length or direction")

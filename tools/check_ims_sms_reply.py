#!/usr/bin/env python3
"""Exercise the installed Thumb hooks in a relocated, dynamically linked ims_rrm image.

The stock notification, header, string, URI and SDP code and the PLT run for real. Imports are resolved by name, and an import
without a model here fails the check. Only the phone boundary is replaced: the modem notification, the
construction of the outgoing request and the SIP transaction.
"""

import re
import struct
import sys
from pathlib import Path

from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_MODE_THUMB, Uc
from unicorn.arm_const import (
    UC_ARM_REG_CPSR, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
    UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7,
    UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11, UC_ARM_REG_SP,
)


REGS = (
    UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4,
    UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8, UC_ARM_REG_R9,
    UC_ARM_REG_R10, UC_ARM_REG_R11,
)
DYNSYM, DYNSTR = 0x420, 0x3560
PLT, PLT_END = 0x5A860, 0x5C974
RELOCATIONS = ((0x6C48, 0x526E8), (0x59330, 0x1530))  # .rel.dyn, .rel.plt
SCRATCH = 0x1000000
STACK = SCRATCH + 0x8000
PDU = SCRATCH + 0x100
API = SCRATCH + 0x200
MANAGER = SCRATCH + 0x400
STOCK_TO, STOCK_REQUEST = SCRATCH + 0x600, STACK + 800
RETURN = SCRATCH + 0x700
WRAPPER, OUT_WRAPPER = SCRATCH + 0x800, SCRATCH + 0x810
NAME, VALUE = SCRATCH + 0x2100, SCRATCH + 0x2200
MESSAGES = SCRATCH + 0x4000
HEAP, HEAP_SIZE = 0x2000000, 0x400000
LIB = 0x3000000
DATA = 0x3100000
NOT_MODELLED = 0xF0000000  # never mapped: using an imported object without a model stops the check
# Stock functions the test itself calls to build a message and read results.
SET_HEADER, HEADER_COUNT, GET_HEADER = 0x218E80, 0x218586, 0x218574
FIND, GET_OR_CREATE = 0x1624D0, 0x163216  # in a map of names to numbers
PUBLISH, GET_RAN = 0xF42B0, 0xB0F58
URI_CONSTRUCT, URI_TO_STRING = 0x23EA94, 0x23CC52


class Handset:
    def __init__(self, path, base):
        self.base = base
        self.image = path.read_bytes()
        self.u = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
        self.u.mem_map(base, 0x4B0000)
        self.u.mem_write(base, self.image)
        self.u.mem_map(SCRATCH, 0x10000)
        self.u.mem_map(HEAP, HEAP_SIZE)
        self.u.mem_map(LIB, 0x10000)
        self.u.mem_write(LIB, struct.pack("<I", 0xE12FFF1E) * 0x4000)  # bx lr
        self.heap = HEAP
        self.u.mem_map(DATA, 0x2000)
        self.objects = {"__stack_chk_guard": DATA, "_Tolotab": DATA + 4, "_Touptab": DATA + 8}
        self.write(DATA, 0x5AFEC0DE, DATA + 0x1000, DATA + 0x1200)
        for table, convert in ((DATA + 0x1000, str.lower), (DATA + 0x1200, str.upper)):
            self.u.mem_write(table, struct.pack("<256H", *(ord(convert(chr(i))) if i < 128 else i for i in range(256))))
        self.imports = {}
        self.used = set()
        self.link()
        self.u.hook_add(UC_HOOK_CODE, self.step)
        self.now = 10
        self.messages = 0
        self.destination = []
        self.sent = 0
        self.forwarded = 0
        self.held = 0
        self.outgoing_message = 0
        self.finished = False
        self.stop_at = None
        self.stubs = {}  # address: function(args, stack) standing in for a method of a fake object

    def link(self):
        image, base = self.image, self.base
        memory = bytearray(self.u.mem_read(base, 0x4B0000))
        slots = {}
        for start, size in RELOCATIONS:
            for at, info in struct.iter_unpack("<II", image[start:start + size]):
                kind, symbol = info & 0xFF, info >> 8
                addend = struct.unpack_from("<I", memory, at)[0]
                if kind == 23:  # R_ARM_RELATIVE
                    value = base + addend
                else:
                    name, value, _size, what, _other, section = struct.unpack_from("<IIIBBH", image, DYNSYM + 16 * symbol)
                    if section:
                        value += base
                    else:
                        begin = DYNSTR + name
                        name = image[begin:image.index(b"\0", begin)].decode()
                        if what & 0xF == 1:  # an object, not a function
                            value = self.objects.get(name, NOT_MODELLED)
                        else:
                            value = slots.setdefault(name, LIB + 16 * len(slots))
                    if kind == 2:  # R_ARM_ABS32
                        value += addend
                    elif kind not in (21, 22):  # GLOB_DAT, JUMP_SLOT
                        raise ValueError(f"relocation type {kind} at {at:#x}")
                struct.pack_into("<I", memory, at, value & 0xFFFFFFFF)
        self.u.mem_write(base, bytes(memory))
        self.imports = {address: name for name, address in slots.items()}

    def write(self, at, *values):
        self.u.mem_write(at, struct.pack(f"<{len(values)}I", *values))

    def read(self, at):
        return struct.unpack("<I", self.u.mem_read(at, 4))[0]

    def cstring(self, at):
        data = bytearray()
        while (byte := self.u.mem_read(at + len(data), 1)[0]):
            data.append(byte)
        return data.decode("latin-1")

    def libc(self, name, args):
        u = self.u
        a, b, c = args[:3]
        if name in ("malloc", "_Znwj", "_Znaj", "calloc"):
            size = a * b if name == "calloc" else a
            at, self.heap = self.heap, self.heap + (size + 15 & ~7)
            assert self.heap < HEAP + HEAP_SIZE
            u.mem_write(at, (b"\0" if name == "calloc" else b"\xa5") * size)
            return at
        if name in ("free", "_ZdlPv", "_ZdaPv"):
            return 0
        if name in ("memcpy", "memmove"):
            u.mem_write(a, bytes(u.mem_read(b, c)))
            return a
        if name == "memset":
            u.mem_write(a, bytes([b & 0xFF]) * c)
            return a
        if name == "memcmp":
            x, y = bytes(u.mem_read(a, c)), bytes(u.mem_read(b, c))
            return (x > y) - (x < y)
        if name == "strlen":
            return len(self.cstring(a))
        if name in ("strcmp", "strcasecmp", "stricmp", "strncmp", "strncasecmp", "strnicmp"):
            x, y = self.cstring(a), self.cstring(b)
            if "strn" in name:
                x, y = x[:c], y[:c]
            if "case" in name or "icmp" in name:
                x, y = x.lower(), y.lower()
            return (x > y) - (x < y)
        if name in ("strchr", "strrchr"):
            text = self.cstring(a) + "\0"
            at = text.find(chr(b)) if name == "strchr" else text.rfind(chr(b))
            return a + at if at >= 0 else 0
        if name in ("strpbrk", "strcspn", "strspn"):
            text, wanted = self.cstring(a), self.cstring(b)
            keep = name != "strspn"
            at = next((i for i, ch in enumerate(text) if (ch in wanted) == keep), len(text))
            return at if name != "strpbrk" else a + at if at < len(text) else 0
        if name == "strstr":
            at = self.cstring(a).find(self.cstring(b))
            return a + at if at >= 0 else 0
        if name in ("atoi", "strtol", "strtoul"):
            text = self.cstring(a).strip()
            digits = text[:next((i for i, ch in enumerate(text) if not ch.isdigit()), len(text))]
            return int(digits or 0)
        if name in ("tolower", "toupper"):
            return ord(getattr(chr(a), name[2:])())
        if name in ("__aeabi_uidivmod", "__aeabi_uidiv"):
            u.reg_write(UC_ARM_REG_R1, a % b)
            return a // b
        if name.startswith("atomic_"):  # QNX: the _value forms return the old value
            old = self.read(a)
            changed = {"add": old + b, "sub": old - b, "set": old | b, "clr": old & ~b}[name.split("_")[1]]
            self.write(a, changed & 0xFFFFFFFF)
            return old
        if name == "vsnprintf":
            values = iter(range(args[3], args[3] + 64, 4))
            render = {"s": self.cstring, "d": str, "u": str, "x": "{:x}".format}
            text = re.sub(r"%([sdux])", lambda m: render[m[1]](self.read(next(values))), self.cstring(c))
            assert "%" not in text
            if b:
                u.mem_write(a, text.encode("latin-1")[:b - 1] + b"\0")
            return len(text)
        if name in ("slog2f", "pthread_self"):
            return 0
        if name == "clock_gettime":
            assert a == 2  # CLOCK_MONOTONIC on QNX
            self.write(b, self.now, 0)
            return 0
        if name == "pthread_mutex_init":
            assert b == 0
            return 0
        if name == "pthread_mutex_lock":
            self.held += 1
            assert self.held == 1
            return 0
        if name == "pthread_mutex_unlock":
            self.held -= 1
            assert self.held == 0
            return 0
        raise AssertionError(f"no model for import {name}")

    def step(self, u, address, _size, _data):
        args = [u.reg_read(reg) for reg in REGS[:4]]
        if LIB <= address < LIB + 0x10000:
            name = self.imports[address]
            self.used.add(name)
            u.reg_write(UC_ARM_REG_R0, self.libc(name, args) & 0xFFFFFFFF)
            return
        offset = address - self.base
        if offset in (0xDB5A8, 0x7CA90, self.stop_at) or address == RETURN:
            self.finished = True
            u.emu_stop()
            return
        if PLT <= offset < PLT_END and not u.reg_read(UC_ARM_REG_CPSR) & 0x20:
            # "bx pc" is the Thumb way in. Run as ARM it is a store that happens only with N set.
            assert u.mem_read(address, 2) != b"\x78\x47", f"ARM call to the Thumb stub at {offset:#x}"
        stack = u.reg_read(UC_ARM_REG_SP)
        ret = u.reg_read(UC_ARM_REG_LR)
        if address in self.stubs:
            u.reg_write(UC_ARM_REG_R0, self.stubs[address](args, stack) or 0)
            u.reg_write(UC_ARM_REG_PC, ret)
            return

        if offset == 0x11EC60:  # notify the modem
            assert args[:2] == [0x111, STACK + 0xF4] and args[3] == 0
            self.notification = bytes(u.mem_read(args[1], args[2]))
            self.forwarded += 1
            result = 0
        elif offset == 0xEDF16:  # the second log
            result = 0
        elif offset == GET_RAN:  # the listener's networks: Wi-Fi and LTE
            self.write(args[1], 0x200002)
            result = 0
        elif offset == 0xBEACA:  # ifcRanTypeChanged has stored the engine's network: enough
            self.finished = True
            u.reg_write(UC_ARM_REG_SP, STACK)
            u.emu_stop()
            return
        elif offset in (0x303A5C, 0x304300):  # build the request: SP holds the To URI and the body
            self.destination.append(self.read(stack))
            self.write(args[0], 0, self.outgoing_message)
            result = 0
        elif offset == 0x11E560:  # the new request's own Call-ID
            result = SCRATCH + 0x900
        elif offset == 0x1B5D54:  # Request-URI
            assert args[0] == self.outgoing_message
            self.destination.append(args[1])
            result = 0
        elif offset in (0x2EE33A, 0x2EE3CA):
            # Destination and headers are set. Read the URIs while they exist, then leave through the builder's
            # stack frame instead of starting a SIP transaction.
            self.sent += 1
            self.destination = [self.uri_text(uri) for uri in self.destination]
            for index, reg in enumerate(REGS[4:]):
                u.reg_write(reg, self.read(stack + 76 + 4 * index))
            ret = self.read(stack + 108)
            u.reg_write(UC_ARM_REG_SP, stack + 112)
            result = 0
        else:
            return

        u.reg_write(UC_ARM_REG_R0, result)
        u.reg_write(UC_ARM_REG_PC, ret)

    def uri_text(self, uri):
        # A second engine call cannot nest inside a hook, so compare the text the parser kept.
        return uri if isinstance(uri, str) else self.uris.get(uri) or self.kept_uri(uri)

    def kept_uri(self, uri):
        """host and port strings held by the native URI object, joined for comparison"""
        words = [self.read(uri + at) for at in range(0, 124, 4)]
        return tuple(self.cstring(word) for word in words if HEAP <= word < self.heap)

    def start(self, offset, args, sp=STACK):
        self.finished = False
        for reg, value in zip(REGS, args):
            self.u.reg_write(reg, value)
        self.u.reg_write(UC_ARM_REG_SP, sp)
        self.u.reg_write(UC_ARM_REG_LR, RETURN | 1)
        self.u.emu_start((self.base + offset) | 1, 0, count=1000000)
        assert self.finished, f"stopped at {self.u.reg_read(UC_ARM_REG_PC) - self.base:#x}"
        assert self.u.reg_read(UC_ARM_REG_SP) == sp
        assert self.held == 0
        return self.u.reg_read(UC_ARM_REG_R0)

    def call(self, offset, *args):
        return self.start(offset, args, STACK - 0x1000)

    def message(self, headers=()):
        at = MESSAGES + 0x400 * (self.messages % 16)
        self.messages += 1
        self.u.mem_write(at, bytes(0x400))
        # An empty header map, as its constructor leaves it: entries per block, then the number of buckets.
        self.write(at + 8, 10)
        self.write(at + 0x18, 17)
        for name, value in headers:
            self.u.mem_write(NAME, name.encode() + b"\0")
            self.u.mem_write(VALUE, value.encode() + b"\0")
            self.call(SET_HEADER, at, NAME, VALUE)
        return at

    def header(self, message, name):
        self.u.mem_write(NAME, name.encode() + b"\0")
        if not self.call(HEADER_COUNT, message, NAME):
            return None
        return self.cstring(self.read(self.call(GET_HEADER, message, NAME, 0)))

    def native_uri(self, text):
        at = SCRATCH + 0xA00
        self.u.mem_write(at, bytes(0x80))
        self.u.mem_write(VALUE, text.encode() + b"\0")
        self.call(URI_CONSTRUCT, at, VALUE)
        return self.kept_uri(at)

    def incoming(self, kind, reference, call_id, gateway, manager=MANAGER, family=0, rest=b""):
        """Runs onSmsRaw from the point where it accepted the text; returns the RPDU the modem process gets."""
        headers = [("Call-ID", call_id)]
        if gateway is not None:
            headers.append(("P-Asserted-Identity", gateway))
        self.write(WRAPPER, 0, self.message(headers))
        pdu = bytes((kind, reference)) + rest
        self.u.mem_write(PDU, pdu)
        self.write(manager + 0x1CC, 0x111)
        self.write(STACK + 48, SCRATCH + 0xB00, PDU)
        self.write(STACK + 68, family)
        self.write(STACK + 804, WRAPPER)
        count = self.forwarded
        self.start(0xDB54C, [0, 0, 0, 0, 0, 0, 0, 0, len(pdu), manager])
        assert self.forwarded == count + 1
        tag, size = struct.unpack_from("<HH", self.notification, 4)
        assert tag == 0x1041
        return self.notification[8:8 + len(pdu)]

    def media_line(self, formats, port=0):
        """The m= line the stock SDP writer makes for a video media with these payload numbers."""
        media, table, text = SCRATCH + 0xB00, SCRATCH + 0xF00, SCRATCH + 0x1FF0
        self.u.mem_write(media, bytes(0x400))
        self.u.mem_write(NAME, b"video\0RTP/AVP\0")
        self.write(media, NAME, port, 1)
        self.write(media + 0x11C, NAME + 6)
        self.write(media + 0x10C, table, len(formats))
        for index, number in enumerate(formats):
            self.write(table + 12 * index, number, 0, 1)
        self.write(text, 0)
        owner = SCRATCH + 0x1E00
        self.write(owner + 0x180, media)
        self.write(STACK + 0x24, self.base + 0x39313B)
        self.stop_at = 0x2066DA
        self.start(0x206648, [0, 0, 0, 0, 0, owner, text, 0, 0, 0, 0])
        self.stop_at = None
        return self.cstring(self.read(text))

    def outgoing(self, kind, reference, call_id=None, gateway=None, manager=MANAGER, family=0):
        expected = [self.native_uri(gateway)] * 2 if gateway else ["stock To", "stock Request-URI"]
        assert all(expected)
        self.uris = {STOCK_TO: "stock To", STOCK_REQUEST: "stock Request-URI"}
        self.destination = []
        self.outgoing_message = self.message()
        self.u.mem_write(PDU, bytes((kind, reference)))
        self.write(API + 128, family)
        content_type = "application/vnd.3gpp2.sms" if family else "application/vnd.3gpp.sms"
        self.u.mem_write(SCRATCH + 0x2000, content_type.encode() + b"\0")
        self.write(STACK, SCRATCH + 0x2000, PDU, 2, 0, self.empty_string())
        count = self.sent
        self.start(0x7CA8C, [SCRATCH + 0xD00, 0, STOCK_TO, 0, API, 0, 0, manager,
                            0, (self.base + 0x2EE2C4) | 1])
        assert self.sent == count + 1
        assert self.destination == expected, (self.destination, expected)
        assert self.header(self.outgoing_message, "In-Reply-To") == call_id

    def empty_string(self):
        """A stock string object for the builder to store the new Call-ID in, and one for it to copy."""
        for at in (SCRATCH + 0x900, SCRATCH + 0x3000):
            self.write(at, 0)
        return SCRATCH + 0x3000


    def offered_bandwidth(self, media_as):
        """The session AS value of a new offer with one media: None when there is no such line."""
        media, session = SCRATCH + 0xB00, SCRATCH + 0xC00
        for at in (media, session + 0x150):
            self.u.mem_write(at, bytes(0x80))
            self.write(at, 10)  # an empty map: entries per block, then the number of buckets
            self.write(at + 0x10, 17)
        self.u.mem_write(NAME, b"AS\0")
        if media_as is not None:
            self.write(self.call(GET_OR_CREATE, media, NAME), media_as)
        self.stop_at = 0x1A4F2E
        self.start(0x1A4F0A, [media, NAME, 0, 0, 0, session, 0, 0])
        assert bool(self.call(FIND, media, NAME)) == (media_as is not None)
        total = media_as or 0
        self.stop_at = 0x1A4F4C
        self.start(0x1A4F40, [0, 0, 0, 0, 0, session, 0, total])
        self.stop_at = None
        found = self.call(FIND, session + 0x150, NAME)
        return self.read(found + 4) if found else None

    def engine_network(self, kind, event, current, wifi, network):
        """The engine's network, registered over Wi-Fi, after netmon publishes an interface event."""
        netmon, head, node, record, tunnel = (SCRATCH + 0x3400 + 0x200 * i for i in range(5))
        engine = SCRATCH + 0x5000
        self.u.mem_write(netmon, bytes(0xA00))
        self.u.mem_write(engine, bytes(0x800))
        self.write(engine + 4, self.base + 0x45C458, current)  # its listener: stock table, current interface
        self.write(engine + 0x1F0, 2)
        self.write(engine + 0x26C, 5)
        self.write(netmon + 8, head)
        self.write(head, node)
        self.write(node, head, head, engine + 4)
        if wifi is not None:
            self.write(netmon + 0x14, tunnel)
            self.write(tunnel + 4, wifi)
        self.write(netmon + 0x10 + 4 * kind, record)
        self.write(record, 0, 1, 0, network)
        self.start(PUBLISH, [netmon, kind, event])
        return self.read(engine + 0x1F0)

    def network_without_interface(self, before, network):
        """The engine's network after ifcSwitch without a usable interface."""
        info, engine = SCRATCH + 0x3400, SCRATCH + 0x5000
        self.u.mem_write(info, bytes(0x200))
        self.u.mem_write(engine, bytes(0x800))
        self.write(info + 0x98, network)
        self.write(engine + 0x1D0, 0x200002)
        self.write(engine + 0x1F0, before)
        self.stop_at = 0xC6750
        self.start(0xC5A38, [0, 0, 0, 0, info, 0, engine])
        self.stop_at = None
        return self.read(engine + 0x1F0)

    def reconnect_timer(self, state, transport):
        """What onTimer(RECONNECT) asks of a SIP stack in this state, holding a transport or none."""
        client, stack, held, table, methods = (SCRATCH + 0x5000 + 0x200 * i for i in range(5))
        sp, seen = STACK - 0x800, []
        self.u.mem_write(client, bytes(0xA00))
        self.u.mem_write(sp, b"\xa5" * 0xE8)
        self.u.mem_write(NAME, struct.pack("<III", 9, 9, 1) + b"RECONNECT\0")  # length first, then the characters
        self.write(client + 0xBC, NAME + 12)

        def method(slot, function):
            at = methods + 4 * len(self.stubs)
            self.stubs[at] = function
            self.write(table + slot, at | 1)

        def get_transport(args, at):
            assert args[1:] == [stack, state, 0] and self.read(at) == 0xFFFFFFFF
            self.write(args[0], held if transport else 0)
            seen.append("get")

        self.write(client + 0x68, stack)
        self.write(stack, table)
        self.write(held, table)
        method(0x90, lambda args, at: state)
        method(0x9C, get_transport)
        method(0x3C, lambda args, at: SCRATCH + 0x900)
        method(0x44, lambda args, at: seen.append("connect"))
        method(0x04, lambda args, at: seen.append("release"))
        for offset in (0x23CC5A, 0x17CEB0, 0x66140):  # the address to connect to
            self.stubs[self.base + offset] = lambda args, at: args[0]
        self.stop_at = 0x152F70
        self.start(0x152F08, [0, 0, 0, 0, client, 0, 0, client + 0xBC, 0], sp)
        self.stop_at = None
        self.stubs = {}
        return seen


def check(path, base):
    phone = Handset(path, base)
    gateway = "sip:gateway.example.net"
    alternate = "sip:[2001:db8::8]:5060"
    assert phone.native_uri(gateway) != phone.native_uri(alternate)
    phone.incoming(1, 3, "id-3", f"SMS Gateway <{gateway}>")
    phone.incoming(3, 3, "outgoing-ack", alternate)
    phone.incoming(1, 4, "id-4", alternate)
    phone.outgoing(0, 3)
    phone.outgoing(2, 3, "id-3", gateway)
    phone.outgoing(2, 3)
    phone.outgoing(4, 4, "id-4", alternate)
    phone.outgoing(2, 200)

    phone.incoming(1, 5, "old", gateway)
    phone.incoming(1, 5, "new", alternate)
    phone.outgoing(2, 5)
    phone.incoming(1, 6, "valid", gateway)
    phone.incoming(1, 6, "bad\r\nheader", gateway)
    phone.outgoing(2, 6)
    phone.incoming(1, 7, "expired", gateway)
    phone.now += 45
    phone.outgoing(2, 7)
    phone.incoming(1, 8, "one-manager", gateway)
    phone.outgoing(2, 8, manager=MANAGER + 4)
    phone.outgoing(2, 8, "one-manager", gateway)
    phone.incoming(1, 9, "domain-mismatch", gateway, family=1)
    phone.outgoing(2, 9)
    phone.incoming(1, 10, "skip-3gpp2", gateway)
    phone.outgoing(2, 10, family=1)
    phone.outgoing(2, 10, "skip-3gpp2", gateway)
    phone.incoming(1, 11, "no-gateway", None)
    phone.outgoing(2, 11)
    phone.incoming(1, 12, "bad-uri", "sip:host:port")
    phone.outgoing(2, 12)
    # More unanswered messages than the cache holds: the extra ones keep the stock path.
    phone.now += 45
    for reference in range(20, 30):
        phone.incoming(1, reference, f"full-{reference}", gateway)
    for reference in range(20, 30):
        phone.outgoing(2, reference, *((f"full-{reference}", gateway) if reference < 28 else ()))
    # Silent texts (Type 0) are marked for cellular-services to drop; every other text arrives as it was sent.
    phone.now += 45
    for number in ("91336066600010", "914477", "D0C1E1F1"):  # sender, as type of address and digits
        address = bytes.fromhex(number)
        for pid, first, text in ((0x40, 0x04, b""), (0x40, 0x24, b"hello"), (0x42, 0x04, b"hello"), (0, 0x04, b"hello"),
                                 (0x40, 0x06, b"report"), (0x40, 0x04, b"x" * 140)):
            tpdu = bytes((first, 2 * len(address) - 2)) + address + bytes((pid, 0xF3)) + bytes(7) + bytes((len(text),)) + text
            rest = bytes((7, 0x91)) + bytes(6) + b"\0" + bytes((len(tpdu),)) + tpdu
            wanted = bytearray(b"\x01\x28" + rest)
            if pid == 0x40 and not first & 3:
                at = len(wanted) - len(tpdu)
                wanted[at] |= 0x40
                wanted[at + 3 + len(address) - 1 + 1] = 4
                if text:
                    wanted[-len(text)] = 0xFF
            assert phone.incoming(1, 40, "silent", gateway, rest=rest) == wanted, (number, pid, len(text))
            phone.outgoing(2, 40, "silent", gateway)
            # Cut short anywhere: nothing past the end is read as part of the text or written.
            if len(text) < 6:
                for size in range(len(rest)):
                    got = phone.incoming(1, 40, "silent", gateway, rest=rest[:size])
                    whole = size >= len(rest) - len(text)
                    assert got == (wanted[:2 + size] if whole else b"\x01\x28" + rest[:size])
                    assert bytes(phone.u.mem_read(STACK + 0xFC + 2 + size, 2)) != b"\xff\xff"
                phone.outgoing(2, 40, "silent", gateway)
    assert phone.offered_bandwidth(49) == 49
    assert phone.offered_bandwidth(None) is None
    assert phone.media_line([]) == "m=video 0 RTP/AVP 0\r\n"
    assert phone.media_line([121]) == "m=video 0 RTP/AVP 121\r\n"
    assert phone.media_line([115, 119], 5000) == "m=video 5000 RTP/AVP 115 119\r\n"
    # The call-settings connection (5) must not become the engine's network while the Wi-Fi interface is up.
    for network in (0x200000, 0x8000 | 0x200000):
        assert phone.engine_network(5, 6, 5, 1, network) == 2
        assert phone.engine_network(5, 6, 5, 0, network) == network
        assert phone.engine_network(5, 6, 5, None, network) == network
        assert phone.engine_network(3, 6, 3, 1, network) == network  # the IMS connection itself
        assert phone.engine_network(3, 6, 1, 1, network) == 2
    # 3G is not in the allowed networks. It is recorded, but not over Wi-Fi.
    assert phone.network_without_interface(2, 0x8000) == 2
    assert phone.network_without_interface(0, 0x8000) == 0x8000
    assert phone.network_without_interface(0x200000, 0x8000) == 0x8000
    # The reconnect timer: a stopped stack has no transport to give.
    for state in (1, 2):
        assert phone.reconnect_timer(state, True) == ["get", "connect", "release"]
        assert phone.reconnect_timer(state, False) == ["get"]
    assert phone.reconnect_timer(0, True) == phone.reconnect_timer(3, True) == []
    assert {"clock_gettime", "pthread_mutex_init", "pthread_mutex_lock", "pthread_mutex_unlock"} <= phone.used
    print(f"SMS reply, silent text, SDP, settings and reconnect-timer tests passed at image base {base:#x}")


if __name__ == "__main__":
    for image_base in [int(base, 0) for base in sys.argv[2:]] or (0x10000, 0x810000):
        check(Path(sys.argv[1]), image_base)

#!/usr/bin/env python3
"""Stands in for the display: asks p4cam for tile 0 (or, with "full", for the full picture) and stores what it sends.

  record.py recording.bin [seconds] [full]      set "panel = 127.0.0.1" in the configuration of p4cam
"""
import socket
import struct
import sys
import time

path, seconds = sys.argv[1], float(sys.argv[2]) if len(sys.argv) > 2 else 10
full = "full" in sys.argv[3:]
slot = 4 if full else 0

server = socket.socket()
server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
server.bind(("127.0.0.1", 8081))
server.listen(1)
link, _ = server.accept()
link.settimeout(5)


def read(n):
    data = b""
    while len(data) < n:
        part = link.recv(n - len(data))
        if not part:
            raise SystemExit("p4cam closed the connection")
        data += part
    return data


link.sendall(bytes([ord("S"), slot, 0, int(full)]))
pictures = size = 0
start = None
with open(path, "wb") as out:
    while start is None or time.time() - start < seconds:
        kind, _, _, strip, length = struct.unpack("<cBBBI", read(8))
        frame = read(length)
        start = start or time.time()
        out.write(frame)
        size += length
        if not full or strip == 3:
            pictures += 1
            link.sendall(bytes([ord("A"), slot, 0, 0]))
passed = time.time() - start
print(f"{pictures / passed:.1f} pictures/s, {size * 8 / passed / 1000:.0f} kbit/s")

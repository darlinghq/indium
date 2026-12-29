# Copyright (C) 2026 Lubos Dolezel

import struct
import sys


path, old_text, new_text = sys.argv[1:]
old, new = int(old_text), int(new_text)
data = bytearray(open(path, 'rb').read())
words = list(struct.unpack('<%dI' % (len(data) // 4), data))
matches = 0
offset = 5
while offset < len(words):
    count, opcode = words[offset] >> 16, words[offset] & 0xffff
    if not count or offset + count > len(words):
        raise SystemExit('invalid SPIR-V instruction')
    if opcode == 71 and count == 4 and words[offset + 2] == 1 and words[offset + 3] == old:
        words[offset + 3] = new
        matches += 1
    offset += count
if matches != 1:
    raise SystemExit('expected one SpecId decoration, found %d' % matches)
open(path, 'wb').write(struct.pack('<%dI' % len(words), *words))

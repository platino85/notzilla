#!/usr/bin/env python3
"""Converte un file di testo in un header C con una stringa (per incorporare domlite.js nell'exe)."""
import sys
src, dst, name = sys.argv[1], sys.argv[2], sys.argv[3]
data = open(src, 'rb').read()
with open(dst, 'w') as f:
    f.write('/* generato da tools/embed.py da %s: non modificare */\n' % src.split('/')[-1])
    f.write('static const unsigned int %s_len = %d;\n' % (name, len(data)))
    f.write('static const char %s[] =\n' % name)
    for i in range(0, len(data), 64):
        chunk = data[i:i+64]
        f.write('  "' + ''.join('\\%03o' % b if (b < 32 or b > 126 or b in (34, 92, 63)) else chr(b) for b in chunk) + '"\n')
    f.write(';\n')

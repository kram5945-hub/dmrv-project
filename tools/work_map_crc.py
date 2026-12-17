#!/usr/bin/env python3
"""CRC-32 of a work map table (dmrv_map_work.csv, 16x16) - the same value the board writes
to each log as '# work_map_crc32=...'. Usage: python3 tools/work_map_crc.py dmrv_map_work.csv"""
import struct, sys, zlib

def main(path):
    lines = [l.strip() for l in open(path, encoding='utf-8-sig') if l.strip()]
    head = lines[0]
    d = ';' if len(head.split(';')) >= 17 else ('\t' if len(head.split('\t')) >= 17 else ',')
    mv = []
    for row in lines[1:17]:
        for v in row.split(d)[1:17]:
            v = v.strip().strip('"')
            if d != ',':
                v = v.replace(',', '.')
            mv.append(0xFFFF if v == '' else round(float(v) * 1000))
    if len(mv) != 256:
        sys.exit('expected a 16x16 table')
    if all(x == 0xFFFF for x in mv):
        print('none (empty work map)')
        return
    print('%08X' % zlib.crc32(struct.pack('<256H', *mv)))

if __name__ == '__main__':
    main(sys.argv[1])

# Делает 1-битную PNG-иконку 10x10 для .fap из ASCII-рисунка (без Pillow)
import sys, zlib, struct
def png(rows, path):
    w, h = len(rows[0]), len(rows)
    raw = b""
    for r in rows:
        bits = 0; byte = b""
        val = 0
        for i, ch in enumerate(r.ljust(w)):
            val = (val << 1) | (0 if ch == "X" else 1)
            if i % 8 == 7: byte += bytes([val]); val = 0
        if w % 8: byte += bytes([val << (8 - w % 8)])
        raw += b"\x00" + byte
    def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 1, 0, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")
    open(path, "wb").write(data)
ICONS = {
 "card_insight": ["XXXXXXXXX.","X.......X.","X.XX....X.","X.XX....X.","X.......X.","X..XXXX.X.","XXXXXXXXX.","....X.X.X.","...X.X.X..","..........."[:10]],
 "jam_watch":    ["....X.....","...XXX....","..X.X.X...",".X..X..X..","....X.....","X.X.X.X.X.",".X.X.X.X.X","....X.....","...XXX....","..XXXXX..."],
 "rune_keeper":  ["....X.....","...XXX....","..X.X.X...",".X..X..X..","X.XXXXX.X.",".X..X..X..","..X.X.X...","...XXX....","....X.....",".........."],
}
for k, v in ICONS.items(): png(v, sys.argv[1] + "/" + k + "/icon.png")

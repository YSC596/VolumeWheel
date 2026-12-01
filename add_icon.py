#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
把 .ico 直接嵌入 EXE：在 PE 尾部新增一个 .rsrc 节，构造
RT_ICON(3) + RT_GROUP_ICON(14) 三层资源目录树，并更新 PE 头。

不依赖 windres / rc.exe / MSVC，纯 Python 按字节构造，结果等价于
windres 生成的资源。用法：
    python3 add_icon.py bare.exe app.ico out.exe
"""
import struct, sys, os

RT_ICON = 3
RT_GROUP_ICON = 14
LANG = 0x0409          # 英语(美国)，资源查找时任意语言都能命中


def align(v, a):
    return (v + a - 1) // a * a


def parse_ico(path):
    d = open(path, "rb").read()
    reserved, typ, count = struct.unpack_from("<HHH", d, 0)
    assert reserved == 0 and typ == 1, "不是有效的 ICO 文件"
    out = []
    for i in range(count):
        o = 6 + i * 16
        w, h, colors, resv, planes, bits, size, off = struct.unpack_from("<BBBBHHII", d, o)
        blob = d[off:off + size]
        assert len(blob) == size, "ICO 条目数据被截断"
        out.append((w or 256, h or 256, bits, blob))
    return out


def build_resource_section(icons, new_rva):
    """返回 .rsrc 节数据（相对节起点的偏移树 + 图标数据）。"""
    n = len(icons)

    # ---- 先规划各块在节内的偏移 ----
    off_l1 = 0                                   # 类型目录
    off_l2_icon = off_l1 + 16 + 2 * 8            # RT_ICON 的名字目录
    off_l2_group = off_l2_icon + 16 + n * 8      # RT_GROUP_ICON 的名字目录
    off_l3 = off_l2_group + 16 + 1 * 8           # n+1 个语言目录，每个 24B
    off_de = off_l3 + (n + 1) * 24               # n+1 个 IMAGE_RESOURCE_DATA_ENTRY
    off_data = align(off_de + (n + 1) * 16, 4)

    # 数据区：GRPICONDIR 在前，随后依次是各 RT_ICON 的 DIB
    grp = bytearray(struct.pack("<HHH", 0, 1, n))
    icon_offs = []
    cur = off_data + (6 + 14 * n)
    for i, (w, h, bits, blob) in enumerate(icons):
        cur = align(cur, 4)
        icon_offs.append(cur)
        grp += struct.pack("<BBBBHHIH",
                           w if w < 256 else 0, h if h < 256 else 0,
                           0, 0, 1, bits, len(blob), i + 1)
        cur += len(blob)
    total = cur

    buf = bytearray(total)

    def put_dir(off, entries):
        """entries: [(id, offset_to_data_or_dir, is_dir)]，按 id 升序。"""
        named, ids = 0, len(entries)
        struct.pack_into("<IIHHHH", buf, off, 0, 0, 0, 0, named, ids)
        for k, (eid, target, is_dir) in enumerate(entries):
            struct.pack_into("<II", buf, off + 16 + k * 8,
                             eid, target | (0x80000000 if is_dir else 0))

    def put_data_entry(off, rva, size):
        struct.pack_into("<IIII", buf, off, rva, size, 0, 0)

    # Level 1: 类型
    put_dir(off_l1, [(RT_ICON, off_l2_icon, True),
                     (RT_GROUP_ICON, off_l2_group, True)])

    # Level 2: RT_ICON 的 N 个 ID -> 各自语言目录；RT_GROUP_ICON 的 ID 1
    icon_l3 = [(i + 1, off_l3 + i * 24, True) for i in range(n)]
    put_dir(off_l2_icon, icon_l3)
    put_dir(off_l2_group, [(1, off_l3 + n * 24, True)])

    # Level 3: 语言 -> 数据条目
    for i in range(n):
        put_dir(off_l3 + i * 24,
                [(LANG, off_de + i * 16, False)])
    put_dir(off_l3 + n * 24,
            [(LANG, off_de + n * 16, False)])

    # IMAGE_RESOURCE_DATA_ENTRY：OffsetToData 是绝对 RVA
    for i, (_, _, _, blob) in enumerate(icons):
        put_data_entry(off_de + i * 16, new_rva + icon_offs[i], len(blob))
    put_data_entry(off_de + n * 16, new_rva + off_data, len(grp))

    # 原始数据
    buf[off_data:off_data + len(grp)] = grp
    for i, (_, _, _, blob) in enumerate(icons):
        o = icon_offs[i]
        buf[o:o + len(blob)] = blob

    return bytes(buf)


def inject(exe_path, ico_path, out_path):
    d = bytearray(open(exe_path, "rb").read())
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    assert d[pe:pe + 4] == b"PE\0\0", "不是 PE 文件"

    coff = pe + 4
    nsec = struct.unpack_from("<H", d, coff + 2)[0]
    optsz = struct.unpack_from("<H", d, coff + 16)[0]
    opt = coff + 20
    magic = struct.unpack_from("<H", d, opt)[0]
    assert magic == 0x20B, "仅支持 PE32+ (x64)"

    sect_align = struct.unpack_from("<I", d, opt + 32)[0]
    file_align = struct.unpack_from("<I", d, opt + 36)[0]
    size_image = struct.unpack_from("<I", d, opt + 56)[0]
    size_headers = struct.unpack_from("<I", d, opt + 60)[0]
    nrva = struct.unpack_from("<I", d, opt + 108)[0]
    assert nrva >= 3, "数据目录项太少"
    res_dir_off = opt + 112 + 2 * 8
    assert struct.unpack_from("<I", d, res_dir_off)[0] == 0, "EXE 已有资源表，请传入未注入的版本"

    sect_tbl = opt + optsz
    assert sect_tbl + (nsec + 1) * 40 <= size_headers, "PE 头空间不足，无法追加节表项"

    # 现有节不能与之冲突
    for i in range(nsec):
        s = sect_tbl + i * 40
        assert d[s:s + 6] != b".rsrc\0", "已有 .rsrc 节"

    new_rva = align(size_image, sect_align)
    icons = parse_ico(ico_path)
    rsrc = build_resource_section(icons, new_rva)

    raw_size = align(len(rsrc), file_align)
    raw_ptr = align(len(d), file_align)

    # 追加节数据（中间补 0 对齐）
    d.extend(b"\0" * (raw_ptr - len(d)))
    d.extend(rsrc)
    d.extend(b"\0" * (raw_size - len(rsrc)))

    # 新节头
    s = sect_tbl + nsec * 40
    d[s:s + 8] = b".rsrc\0\0\0"
    struct.pack_into("<IIII", d, s + 8, len(rsrc), new_rva, raw_size, raw_ptr)
    # +24 起是重定位/行号信息，+36 才是 Characteristics。
    # 若误从 +20 写，会把 PointerToRawData 清零，Windows 就找不到资源数据。
    struct.pack_into("<IIHHI", d, s + 24, 0, 0, 0, 0, 0x40000040)

    # 更新 PE 头
    struct.pack_into("<H", d, coff + 2, nsec + 1)
    struct.pack_into("<I", d, opt + 56, align(new_rva + len(rsrc), sect_align))
    struct.pack_into("<II", d, res_dir_off, new_rva, len(rsrc))

    open(out_path, "wb").write(d)
    return len(icons), len(rsrc), new_rva, raw_size


def main():
    if len(sys.argv) != 4:
        print(__doc__)
        sys.exit(1)
    exe, ico, out = sys.argv[1:]
    n, rsz, rva, raw = inject(exe, ico, out)
    print(f"OK: {os.path.basename(out)} <- {os.path.basename(ico)} "
          f"({n} 个尺寸, .rsrc {rsz} B, RVA 0x{rva:x}, raw {raw} B)")


if __name__ == "__main__":
    main()

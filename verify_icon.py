#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""校验注入图标后的 EXE：PE 头、资源树、每个 RT_ICON 的 DIB、GRPICONDIR。"""
import struct, sys, os

RT_ICON, RT_GROUP_ICON = 3, 14


def check(path):
    d = open(path, "rb").read()
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    assert d[pe:pe + 4] == b"PE\0\0"
    coff = pe + 4
    nsec = struct.unpack_from("<H", d, coff + 2)[0]
    optsz = struct.unpack_from("<H", d, coff + 16)[0]
    opt = coff + 20
    sect_align = struct.unpack_from("<I", d, opt + 32)[0]
    file_align = struct.unpack_from("<I", d, opt + 36)[0]
    size_image = struct.unpack_from("<I", d, opt + 56)[0]
    size_headers = struct.unpack_from("<I", d, opt + 60)[0]
    res_rva, res_size = struct.unpack_from("<II", d, opt + 112 + 16)
    assert res_rva and res_size, "缺少资源目录"

    sect_tbl = opt + optsz
    assert sect_tbl + nsec * 40 <= size_headers, "节表越界"

    secs = {}
    for i in range(nsec):
        s = sect_tbl + i * 40
        name = d[s:s + 8].rstrip(b"\0").decode("ascii", "replace")
        vsize, vaddr, rawsize, rawptr = struct.unpack_from("<IIII", d, s + 8)
        secs[name] = (vaddr, vsize, rawptr, rawsize)
    assert ".rsrc" in secs, "没有 .rsrc 节"
    rvaddr, rvsize, rrawptr, rrawsize = secs[".rsrc"]
    assert res_rva == rvaddr and res_size == rvsize, "资源目录与 .rsrc 节不一致"
    assert rrawptr + rrawsize <= len(d), "资源数据越出文件"
    rsrc = d[rrawptr:rrawptr + rrawsize]
    assert size_image >= rvaddr + rvsize, "SizeOfImage 没覆盖 .rsrc"

    def rva2off(rva):
        for vaddr, vsize, rawptr, rawsize in secs.values():
            if vaddr <= rva < vaddr + max(vsize, rawsize):
                return rawptr + (rva - vaddr)
        raise ValueError("RVA 0x%x 不在任何节内" % rva)

    def rd(rva):
        return d[rva2off(rva):]

    def directory(rva):
        named, ids = struct.unpack_from("<HH", rd(rva), 12)  # +12/+14
        out = []
        for k in range(named + ids):
            eid, target = struct.unpack_from("<II", rd(rva), 16 + k * 8)
            out.append((eid, target & 0x7FFFFFFF, bool(target & 0x80000000)))
        return out

    types = {eid: (t, isdir) for eid, t, isdir in directory(res_rva)}
    assert RT_ICON in types and types[RT_ICON][1], "缺 RT_ICON"
    assert RT_GROUP_ICON in types and types[RT_GROUP_ICON][1], "缺 RT_GROUP_ICON"

    icon_ids = [eid for eid, t, isdir in directory(res_rva + types[RT_ICON][0])]
    group_ids = [eid for eid, t, isdir in directory(res_rva + types[RT_GROUP_ICON][0])]
    assert icon_ids and group_ids, "资源 ID 为空"

    # 逐个 RT_ICON：语言层 -> IMAGE_RESOURCE_DATA_ENTRY -> DIB
    dibs = {}
    for iid in icon_ids:
        l3 = directory(res_rva + next(t for eid, t, _ in
                       directory(res_rva + types[RT_ICON][0]) if eid == iid))
        de_rva = res_rva + l3[0][1]
        data_rva, size = struct.unpack_from("<II", rd(de_rva), 0)
        blob = rd(data_rva)[:size]
        bisize, w, h2, planes, bits = struct.unpack_from("<IiiHH", blob, 0)
        assert bisize == 40 and h2 == 2 * (h2 // 2) and bits == 32, \
            "RT_ICON %d 不是 32bpp DIB" % iid
        assert len(blob) >= 40 + (h2 // 2) * w * 4, "DIB 数据被截断"
        dibs[iid] = (w, h2 // 2, size, blob)

    # GRPICONDIR
    l3 = directory(res_rva + next(t for eid, t, _ in
                   directory(res_rva + types[RT_GROUP_ICON][0]) if eid == group_ids[0]))
    de_rva = res_rva + l3[0][1]
    data_rva, size = struct.unpack_from("<II", rd(de_rva), 0)
    g = rd(data_rva)[:size]
    rsv, typ, cnt = struct.unpack_from("<HHH", g, 0)
    assert rsv == 0 and typ == 1 and cnt == len(icon_ids), "GRPICONDIR 头不对"
    for k in range(cnt):
        bw, bh, bc, br, planes, bits, bytes_in_res, nid = \
            struct.unpack_from("<BBBBHHIH", g, 6 + k * 14)
        assert nid in dibs, "GRPICONDIR 指向不存在的 RT_ICON %d" % nid
        w, h, actual, _ = dibs[nid]
        assert (bw or 256) == w and (bh or 256) == h, "GRPICONDIR 尺寸与 DIB 不符"
        assert bytes_in_res == actual, "GRPICONDIR 长度与 DIB 不符"

    # 导入表仍在，入口点有效
    entry = struct.unpack_from("<I", d, opt + 16)[0]
    assert entry and entry < size_image, "入口点异常"
    imp_rva = struct.unpack_from("<I", d, opt + 112 + 8)[0]
    assert imp_rva, "导入表丢失"

    print(f"{os.path.basename(path):28s} {len(d):6d} B | "
          f"节 {nsec} 个 | 图标 {cnt} 个尺寸 "
          f"{sorted((dibs[i][0], dibs[i][1]) for i in icon_ids)} | "
          f"资源 RVA 0x{res_rva:x} | 入口 0x{entry:x}")
    return b"".join(dibs[i][3] for i in sorted(icon_ids))


def main():
    blobs = [check(p) for p in sys.argv[1:]]
    if len(blobs) == 2:
        print("两个 EXE 的图标数据不同:", blobs[0] != blobs[1])


if __name__ == "__main__":
    main()

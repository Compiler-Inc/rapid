func runAnonOffsets() {
    var ws = WithAnonStruct()
    ws.a = 1
    ws.b = 2
    ws.c = 3
    print("as:", ws.a, ws.b, ws.c, MemoryLayout<WithAnonStruct>.size, check_anon_struct(ws))

    var mid = WithAnonStructMid()
    mid.x = 10
    mid.a = 1
    mid.b = 2
    mid.c = 3
    print("mid:", mid.x, mid.a, mid.b, mid.c, MemoryLayout<WithAnonStructMid>.size)

    var nest = WithNestedAnon()
    nest.a = 1
    nest.b = 2
    nest.c = 3
    nest.d = 4
    print("nest:", nest.a, nest.b, nest.c, nest.d, MemoryLayout<WithNestedAnon>.size)

    var pad = WithPaddedAnon()
    pad.a = 5
    pad.b = 6
    pad.c = 7
    print("pad:", pad.a, pad.b, pad.c, MemoryLayout<WithPaddedAnon>.size)

    var tp = WithTrailingPadAnon()
    tp.a = 8
    tp.b = 2
    tp.c = 9
    print("tp:", tp.a, tp.b, tp.c, MemoryLayout<WithTrailingPadAnon>.size, check_trailing_pad(tp))

    var al = WithAlignedAnon()
    al.a = 3
    al.c = 4
    print("al:", al.a, al.c, MemoryLayout<WithAlignedAnon>.size, MemoryLayout<WithAlignedAnon>.alignment, check_aligned_anon(al))

    var pk = WithPackedAnon()
    pk.a = 1
    pk.b = 200
    pk.c = 300
    print("pk:", pk.a, pk.b, pk.c, MemoryLayout<WithPackedAnon>.size, check_packed_anon(pk))

    let fromC = make_anon_struct()
    let tpC = make_trailing_pad()
    var alC = WithAlignedAnon()
    fill_aligned_anon(&alC)
    let pkC = make_packed_anon()
    print("c:", fromC.a, fromC.b, fromC.c, tpC.a, tpC.b, tpC.c, alC.a, alC.c, pkC.a, pkC.b, pkC.c)
}

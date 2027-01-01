var x = 42
let r = withUnsafePointer(to: x) { p -> Int in
    let pb = wrapPtr(p)
    let ob = wrapOptPtr(p)
    let hb = wrapHolder(PtrHolder(ptr: p))
    let gi = wrapGenericInit(p)
    let b = UnsafeBufferPointer(start: p, count: 1)
    let bb = wrapBuf(b)
    return pb.ptr.pointee + (ob.ptr?.pointee ?? 0) + hb.holder.ptr.pointee + bb.buf[0] + gi.raw.load(as: Int.self)
}
let mb = wrapMeta(String.self)
let tb = wrapTag(Tag<String>.code(7))
print(r, mb.meta == String.self)
switch tb.tag {
case .empty: print("empty")
case .code(let n): print("code \(n)")
}
var tok = Token(value: 9)
let tokVal = withUnsafePointer(to: tok) { p in
    wrapPtr(p).ptr.pointee.value
}
print(tokVal)

import Darwin

func sizeOfType<T>(_ type: T.Type) -> Int {
    MemoryLayout<T>.size
}

func check(_ raw: UnsafeMutableRawPointer) -> Int {
    let typed = raw.assumingMemoryBound(to: kevent.self)
    return sizeOfType(type(of: typed.pointee))
}

var event = kevent()
let sz = withUnsafeMutableBytes(of: &event) { buf in
    check(buf.baseAddress!)
}
print(sz == MemoryLayout<kevent>.size)

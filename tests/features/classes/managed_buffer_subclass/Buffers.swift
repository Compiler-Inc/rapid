public struct BufHeader {
    public var count: Int
    public var tag: Int
}

public struct RichHeader {
    public var name: String
    public var count: Int
    public var items: [Int]
}

public final class IntBuf: ManagedBuffer<BufHeader, Int> {
    deinit {
        _ = withUnsafeMutablePointers { hdr, elems in
            elems.deinitialize(count: hdr.pointee.count)
        }
    }
}

open class BaseBuf: ManagedBuffer<RichHeader, String> {
    deinit {
        _ = withUnsafeMutablePointers { hdr, elems in
            elems.deinitialize(count: hdr.pointee.count)
        }
    }
}

public final class DerivedBuf: BaseBuf {
    deinit {}
}

public final class GenBuf<H, E>: ManagedBuffer<H, E> {
    deinit {}
}

public final class HalfBuf<E>: ManagedBuffer<BufHeader, E> {
    deinit {}
}

public func makeIntBuf(_ vals: [Int]) -> IntBuf {
    let b = IntBuf.create(minimumCapacity: vals.count) { _ in
        BufHeader(count: vals.count, tag: 42)
    } as! IntBuf
    b.withUnsafeMutablePointerToElements { ptr in
        for i in 0..<vals.count {
            ptr.advanced(by: i).initialize(to: vals[i])
        }
    }
    return b
}

public func sumIntBuf(_ b: IntBuf) -> Int {
    var total = b.header.tag + b.header.count
    b.withUnsafeMutablePointers { hdr, elems in
        for i in 0..<hdr.pointee.count {
            total += elems[i]
        }
        hdr.pointee.tag += 10
    }
    total += b.header.tag
    return total
}

public func runRichAndGeneric() -> String {
    let b = DerivedBuf.create(minimumCapacity: 2) { _ in
        RichHeader(name: "alpha", count: 2, items: [10, 20])
    } as! DerivedBuf
    b.withUnsafeMutablePointerToElements { ptr in
        ptr.initialize(to: "first")
        ptr.advanced(by: 1).initialize(to: "second")
    }
    var out = b.header.name
    b.withUnsafeMutablePointers { hdr, elems in
        hdr.pointee.name += "-next"
        out += ":" + elems[0] + ":" + elems[1] + ":" + String(hdr.pointee.items[0] + hdr.pointee.items[1])
    }
    out += ":" + b.header.name

    let g = GenBuf<Int, Int>.create(minimumCapacity: 3) { _ in 100 } as! GenBuf<Int, Int>
    g.withUnsafeMutablePointers { hdr, elems in
        elems.initialize(to: 11)
        elems.advanced(by: 1).initialize(to: 22)
        elems.advanced(by: 2).initialize(to: 33)
        hdr.pointee += elems[0] + elems[1] + elems[2]
        elems.deinitialize(count: 3)
    }
    out += ":" + String(g.header)

    let h = HalfBuf<Int>.create(minimumCapacity: 1) { _ in
        BufHeader(count: 1, tag: 9)
    } as! HalfBuf<Int>
    h.withUnsafeMutablePointerToHeader { p in
        p.pointee.tag += 1
    }
    h.withUnsafeMutablePointerToElements { p in
        p.initialize(to: 77)
        out += ":" + String(h.header.tag) + ":" + String(p.pointee)
        p.deinitialize(count: 1)
    }
    return out
}

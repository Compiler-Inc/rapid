import Foundation

public struct ResHeader {
    public var tag: Int
    public var count: Int
    public var link: URL?
}

public final class ResBuf: ManagedBuffer<ResHeader, Int> {
    public var tag: Int {
        return header.tag
    }

    public func updateTag(_ next: Int, link: URL?) {
        header.tag = next
        header.link = link
    }

    public func copyElements() -> [Int] {
        return withUnsafeMutablePointerToElements { ptr in
            var out: [Int] = []
            for i in 0..<header.count {
                out.append(ptr.advanced(by: i).pointee)
            }
            return out
        }
    }

    deinit {
        _ = withUnsafeMutablePointerToElements { ptr in
            ptr.deinitialize(count: header.count)
        }
    }
}

public final class GenResBuf<H, E>: ManagedBuffer<H, E> {
    public func readHeader() -> H {
        return header
    }

    public func writeHeader(_ next: H) {
        header = next
    }

    deinit {}
}

public func readAnyHeader<H, E>(_ buf: ManagedBuffer<H, E>) -> H {
    return buf.header
}

public func runResilientManagedBuffer() -> String {
    let url = URL(string: "https://example.com/item")
    let buf = ResBuf.create(minimumCapacity: 3) { _ in
        ResHeader(tag: 7, count: 3, link: url)
    } as! ResBuf
    buf.withUnsafeMutablePointerToElements { ptr in
        ptr.initialize(to: 10)
        ptr.advanced(by: 1).initialize(to: 20)
        ptr.advanced(by: 2).initialize(to: 30)
    }
    let before = "\(buf.tag):\(buf.header.link?.absoluteString ?? "none")"
    buf.updateTag(42, link: URL(string: "https://example.com/updated"))
    buf.withUnsafeMutablePointerToElements { ptr in
        ptr.advanced(by: 1).pointee = 200
    }
    let elems = buf.copyElements()
    let after = "\(readAnyHeader(buf).tag):\(buf.header.link?.absoluteString ?? "none"):\(elems[0])+\(elems[1])+\(elems[2])"

    let g = GenResBuf<ResHeader, Int>.create(minimumCapacity: 2) { _ in
        ResHeader(tag: 9, count: 2, link: nil)
    } as! GenResBuf<ResHeader, Int>
    g.withUnsafeMutablePointerToElements { ptr in
        ptr.initialize(to: 5)
        ptr.advanced(by: 1).initialize(to: 6)
    }
    let g0 = g.readHeader().tag
    g.writeHeader(ResHeader(tag: 99, count: 2, link: url))
    let g1 = readAnyHeader(g).tag
    let gSum = g.withUnsafeMutablePointerToElements { ptr -> Int in
        let s = ptr[0] + ptr[1]
        ptr.deinitialize(count: 2)
        return s
    }
    return "\(before)|\(after)|\(g0)->\(g1):\(g.readHeader().link?.absoluteString ?? "none"):\(gSum)"
}

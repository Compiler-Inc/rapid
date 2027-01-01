public struct Header {
    public var first: Int
    public var second: Int
    public init(first: Int, second: Int) {
        self.first = first
        self.second = second
    }
}

public final class TopBuf: ManagedBuffer<Header, UInt64> {}

public func makeTopBuf(_ a: Int, _ b: Int) -> TopBuf {
    let raw = TopBuf.create(minimumCapacity: 2, makingHeaderWith: { obj in
        let addr = Int(bitPattern: Unmanaged.passUnretained(obj).toOpaque())
        return Header(first: a, second: addr == 0 ? 0 : b)
    })
    return unsafeDowncast(raw, to: TopBuf.self)
}

public func sumTopBuf(_ buf: TopBuf) -> Int {
    buf.header.first + buf.header.second
}

public struct Container {
    public var storage: Buf
    public init(_ storage: Buf) {
        self.storage = storage
    }
}

extension Container {
    public struct Header {
        public var a: Int
        public var b: Int
        public init(a: Int, b: Int) {
            self.a = a
            self.b = b
        }
    }

    public final class Buf: ManagedBuffer<Header, UInt64> {}
}

extension Container {
    public init(a: Int, b: Int) {
        let raw = Buf.create(minimumCapacity: 2, makingHeaderWith: { obj in
            let addr = Int(bitPattern: Unmanaged.passUnretained(obj).toOpaque())
            return Header(a: a, b: addr == 0 ? 0 : b)
        })
        self.init(unsafeDowncast(raw, to: Buf.self))
    }

    public var a: Int { storage.header.a }
    public var b: Int { storage.header.b }
    public mutating func setB(_ v: Int) { storage.header.b = v }
}

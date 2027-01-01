import Darwin

final class UnionHolder<T> {
    var value: T
    init(_ value: T) { self.value = value }
}

final class UnionBox {
    let sig: UnionHolder<sigval>
    let addr: UnionHolder<in6_addr>
    let sock: UnionHolder<sockaddr_in6>
    let ts: UnionHolder<ip_timestamp>

    init(_ sig: UnsafePointer<sigval>, _ addr: UnsafePointer<in6_addr>,
         _ sock: UnsafePointer<sockaddr_in6>, _ ts: UnsafePointer<ip_timestamp>) {
        self.sig = UnionHolder(sig.pointee)
        self.addr = UnionHolder(addr.pointee)
        self.sock = UnionHolder(sock.pointee)
        self.ts = UnionHolder(ts.pointee)
    }

    func rotate(_ otherSig: inout sigval) {
        swapSigval(&sig.value, &otherSig)
        setSockaddrPort(&sock.value, port: sock.value.sin6_port + 1)
    }

    func copyOut(_ outSig: UnsafeMutablePointer<sigval>, _ outSock: UnsafeMutablePointer<sockaddr_in6>,
                 _ outTs: UnsafeMutablePointer<ip_timestamp>) {
        outSig.pointee = sig.value
        outSock.pointee = sock.value
        outTs.pointee = ts.value
    }
}

func swapSigval(_ a: inout sigval, _ b: inout sigval) {
    let tmp = a
    a = b
    b = tmp
}

func copyAddr6(_ src: UnsafePointer<in6_addr>, _ dst: UnsafeMutablePointer<in6_addr>) {
    dst.pointee = src.pointee
}

func setSockaddrPort(_ sa: inout sockaddr_in6, port: in_port_t) {
    sa.sin6_port = port
}

func swapTimestamp(_ a: inout ip_timestamp, _ b: inout ip_timestamp) {
    let tmp = a
    a = b
    b = tmp
}

func boxUnion<T>(_ value: T) -> UnionHolder<T> {
    UnionHolder(value)
}

import Darwin

func checkUnionLayouts() -> String {
    let s1 = "\(MemoryLayout<sigval>.size)/\(MemoryLayout<sigval>.stride)/\(MemoryLayout<sigval>.alignment)"
    let s1o = "\(MemoryLayout<sigval?>.size)/\(MemoryLayout<sigval?>.stride)/\(MemoryLayout<sigval?>.alignment)"
    let s2 = "\(MemoryLayout<in6_addr>.size)/\(MemoryLayout<in6_addr>.stride)/\(MemoryLayout<in6_addr>.alignment)"
    let s2o = "\(MemoryLayout<in6_addr?>.size)/\(MemoryLayout<in6_addr?>.stride)/\(MemoryLayout<in6_addr?>.alignment)"
    let s3 = "\(MemoryLayout<sockaddr_in6>.size)/\(MemoryLayout<sockaddr_in6>.stride)/\(MemoryLayout<sockaddr_in6>.alignment)"
    let s4 = "\(MemoryLayout<ip_timestamp>.size)/\(MemoryLayout<ip_timestamp>.stride)/\(MemoryLayout<ip_timestamp>.alignment)"
    return "sigval=\(s1) sigval?=\(s1o) in6=\(s2) in6?=\(s2o) sa6=\(s3) ipts=\(s4)"
}

func exerciseSwap(_ a: inout sigval, _ b: inout sigval, _ sa: inout sockaddr_in6, _ ts1: inout ip_timestamp, _ ts2: inout ip_timestamp) -> UnionHolder<in6_addr> {
    swapSigval(&a, &b)
    setSockaddrPort(&sa, port: 8080)
    swapTimestamp(&ts1, &ts2)
    return boxUnion(sa.sin6_addr)
}

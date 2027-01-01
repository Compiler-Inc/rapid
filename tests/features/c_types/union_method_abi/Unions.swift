import Darwin

final class UnionService {
    var sv: sigval
    var addr: in6_addr
    var sa: sockaddr_in6
    var ts: ip_timestamp

    init(_ sv: sigval, _ addr: in6_addr, _ sa: sockaddr_in6, _ ts: ip_timestamp) {
        self.sv = sv
        self.addr = addr
        self.sa = sa
        self.ts = ts
    }

    func getSigval() -> sigval { sv }
    func getIn6() -> in6_addr { addr }
    func getSa6() -> sockaddr_in6 { sa }
    func getTs() -> ip_timestamp { ts }

    func passSigval(_ x: sigval) -> sigval { x }
    func passIn6(_ x: in6_addr) -> in6_addr { x }
    func passSa6(_ x: sockaddr_in6) -> sockaddr_in6 { x }
    func passTs(_ x: ip_timestamp) -> ip_timestamp { x }

    func callCSig(_ f: @convention(c) (sigval) -> sigval, _ x: sigval) -> sigval { f(x) }
    func callCIn6(_ f: @convention(c) (in6_addr) -> in6_addr, _ x: in6_addr) -> in6_addr { f(x) }
    func makeCSigId() -> @convention(c) (sigval) -> sigval { { $0 } }
    func makeCIn6Id() -> @convention(c) (in6_addr) -> in6_addr { { $0 } }
}

struct UnionStruct {
    var sv: sigval
    var addr: in6_addr
    var ts: ip_timestamp

    func retSigval() -> sigval { sv }
    func retIn6() -> in6_addr { addr }
    func retTs() -> ip_timestamp { ts }
}

import Darwin

let sv = sigval(sival_int: 42)
var addr = in6_addr()
addr.__u6_addr.__u6_addr8.0 = 10
addr.__u6_addr.__u6_addr8.15 = 20
var sa = sockaddr_in6()
sa.sin6_port = 8080
sa.sin6_addr = addr
var ts = ip_timestamp()
ts.ipt_len = 12
ts.ipt_timestamp.ipt_time = 900

let svc = UnionService(sv, addr, sa, ts)
let r1 = svc.getSigval()
let r2 = svc.getIn6()
let r3 = svc.getSa6()
let r4 = svc.getTs()
print("cls \(r1.sival_int) \(r2.__u6_addr.__u6_addr8.0) \(r2.__u6_addr.__u6_addr8.15) \(r3.sin6_port) \(r4.ipt_len) \(r4.ipt_timestamp.ipt_time)")

let p1 = svc.passSigval(sv)
let p2 = svc.passIn6(addr)
let p3 = svc.passSa6(sa)
let p4 = svc.passTs(ts)
print("pass \(p1.sival_int) \(p2.__u6_addr.__u6_addr8.15) \(p3.sin6_port) \(p4.ipt_timestamp.ipt_time)")

let c1 = svc.callCSig({ var x = $0; x.sival_int += 7; return x }, sv)
let c2 = svc.callCIn6({ var x = $0; x.__u6_addr.__u6_addr8.0 += 1; x.__u6_addr.__u6_addr8.15 += 2; return x }, addr)
let c3 = svc.makeCSigId()(sv)
let c4 = svc.makeCIn6Id()(addr)
print("cabi \(c1.sival_int) \(c2.__u6_addr.__u6_addr8.0) \(c2.__u6_addr.__u6_addr8.15) \(c3.sival_int) \(c4.__u6_addr.__u6_addr8.15)")

let st = UnionStruct(sv: sv, addr: addr, ts: ts)
print("struct \(st.retSigval().sival_int) \(st.retIn6().__u6_addr.__u6_addr8.15) \(st.retTs().ipt_len) \(st.retTs().ipt_timestamp.ipt_time)")

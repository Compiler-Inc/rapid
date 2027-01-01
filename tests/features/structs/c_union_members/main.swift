import Darwin

print(checkUnionLayouts())

var v1 = sigval(sival_int: 11)
var v2 = sigval(sival_int: 29)
var sa = sockaddr_in6()
sa.sin6_addr.__u6_addr.__u6_addr8.0 = 0xFE
sa.sin6_port = 1234
var ts1 = ip_timestamp()
ts1.ipt_len = 10
var ts2 = ip_timestamp()
ts2.ipt_len = 42

let boxed = exerciseSwap(&v1, &v2, &sa, &ts1, &ts2)

var dst = in6_addr()
withUnsafePointer(to: boxed.value) { src in
    copyAddr6(src, &dst)
}

let ubox = withUnsafePointer(to: v1) { pSig in
    withUnsafePointer(to: dst) { pAddr in
        withUnsafePointer(to: sa) { pSock in
            withUnsafePointer(to: ts1) { pTs in
                UnionBox(pSig, pAddr, pSock, pTs)
            }
        }
    }
}
ubox.rotate(&v2)

var outSig = sigval()
var outSock = sockaddr_in6()
var outTs = ip_timestamp()
ubox.copyOut(&outSig, &outSock, &outTs)

print(outSig.sival_int, v2.sival_int, dst.__u6_addr.__u6_addr8.0, outSock.sin6_port, outTs.ipt_len, ts2.ipt_len)

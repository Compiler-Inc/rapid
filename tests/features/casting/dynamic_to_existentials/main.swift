for p in vals() { print(anyToP(p)?.n as Any, pToS(p)?.n as Any, pToC(p) != nil, pToO(p) != nil, pToPQ(p) != nil) }
for c in cs() { print(cToP(c)?.n as Any, cToCP(c)?.n as Any, cToD(c)?.n as Any, oToQ(c) != nil, anyToP(c)?.n as Any) }
print(anyToP(3) == nil, anyTo([S(), S()])?.count as Any, anyTo([1]) == nil, anyTo(3) == nil)

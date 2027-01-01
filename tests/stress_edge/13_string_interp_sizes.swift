@inline(never) func id<T>(_ x: T) -> T { x }

let x0 = id(0)
let xm = id(-42)
let imin = id(Int.min)
let imax = id(Int.max)
let umax = id(UInt64.max)
let flag = id(true)
let dv = id(3.25)

print("a\(x0)b\(xm)c")
print("a\(imin)b\(imax)c")
print("u\(umax)f\(flag)d\(dv)e")

// >256B and >1024B strings
var s300 = ""
for i in 0..<60 {
    s300 += "[\(i)]"
}
var s1200 = ""
for i in 0..<150 {
    s1200 += "k\(i)=\(i * 3);"
}
print("len300:\(s300.utf8.count) len1200:\(s1200.utf8.count)")

let parts300 = s300.split(separator: "]")
let parts1200 = s1200.split(separator: ";")
print("p300:\(parts300.count),\(String(parts300[0])),\(String(parts300[parts300.count - 1]))")
print("p1200:\(parts1200.count),\(String(parts1200[0])),\(String(parts1200[parts1200.count - 1]))")

// Substring slicing & conversion back to String
let full = "alpha,beta,gamma,delta,epsilon,zeta"
let subs = full.split(separator: ",")
var rebuilt: [String] = []
for sub in subs {
    rebuilt.append(String(sub))
}
print("rebuilt:\(rebuilt.joined(separator: "|"))")

import Foundation
class P: Equatable { static func == (a: P, b: P) -> Bool { a === b } }
class Q: P {}
class R: P {}
let a = Q() == P()
let b = P() != Q()
let c = Q() != P()
let d = Q() != R()
let e = NSNumber(value: 1) != NSString("a")
let f = NSNumber(value: 1) == NSObject()
let g = Q() != nil
let h: P? = nil
let i = h != Q()
let j = Q() == h
let k = [Q()] == [P()]
let m = [P()] != [Q()]
let o = ["k": Q()] == ["k": P()]
let qs = [Q()], ps = [P()]
let r = qs == ps
let s = ps == qs

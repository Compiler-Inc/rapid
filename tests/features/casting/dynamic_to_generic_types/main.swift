protocol P {}; struct S: P, Hashable { var a = 1 }; class C: P {}; final class D: C {}
let xs: [Any] = [1, S(), C(), D(), "s", Optional(3) as Any, Optional<Int>.none as Any, [1, 2], ["a": 1], (1, 2), S.self, D.self, 1.5, Set([1])]
for x in xs { func q<T>(_ v: T) { print(asT(v, Int.self) as Any, isT(v, (any P).self), isT(v, C.self), asT(v, Int?.self) as Any, asT(v, [Any].self) as Any, asT(v, AnyHashable.self) as Any, asT(v, (Int, Int).self) as Any, isT(v, Any.Type.self), isT(v, C.Type.self), isT(v, (any P.Type).self), isT(v, AnyObject.self)) }; _openExistential(x, do: q); q(x) }
print(force(3, Int?.self) as Any, force(D() as C, D.self) is C, force([1], [Any].self))

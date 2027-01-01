enum Metatypes {
class Base { required init() {} }; class Sub: Base {}
struct A { }
static func mb<T: Base>(_ n: String, _ t: T.Type) -> T { log.append("\(n) \(T.self)"); return T() }
static func ma<T>(_ n: String, _ t: T.Type, _ v: Any) -> T { log.append("\(n) \(T.self)"); return v as! T }
static func mo<T>(_ n: String, _ t: T.Type) -> T? { log.append("\(n) \(T.self)"); return nil }
static func ml<T>(_ n: String, _ t: T.Type) -> [T] { log.append("\(n) \(T.self)"); return [] }
static func th<T>(_ n: String, _ t: T.Type) throws -> T { log.append("\(n) \(T.self)"); return A() as! T }
nonisolated(unsafe) static var log: [String] = []
static func all() {
let a: Base = mb("cls", Sub.self); let b: Base? = mb("cls?", Sub.self); let c: [Base] = [mb("cls[]", Sub.self)]
let d: A? = ma("val?", A.self, A()); let e: A?? = ma("val??", A.self, A()); let f: Any = ma("val any", A.self, A())
let ty = Sub.self; let g: Base = mb("var", ty); let h: Base? = mb("var?", ty)
let i: [Base] = ml("list", Sub.self);let k: [A?] = ml("list?", A.self); let k2: [Any] = ml("list any", A.self); let k3: Any? = mo("mo any", A.self); let j: Base? = mo("mo", Sub.self)
let l: A? = try? th("try?", A.self); let m = [1].compactMap { _ in try? th("closure", A.self) }
let bt: Base.Type = Sub.self; let n: Base? = mb("base type var?", bt); let o: Any? = ma("any?", Int.self, 3); let p: Base = c.isEmpty ? mb("t1", Sub.self) : mb("t2", Sub.self)
func q<V>(_: V.Type) -> V? { [1].first.flatMap { try? th("generic \($0)", V.self) } }
_ = q(A.self); func r() -> A? { try? th("ret", A.self) }; _ = r(); func s() -> A? { return try! th("ret!", A.self) }; _ = s()
_ = (a,b,c,d,e,f,g,h,i,j,k,k2,k3,l,m,n,o,p); print(log) }

}

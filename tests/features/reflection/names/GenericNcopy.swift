struct Un27<T: ~Copyable>: ~Copyable { var v: T; init(_ v: consuming T) { self.v = v }; deinit { print("gone") } }
struct NC27: ~Copyable { var a = 1 }
enum Mb27<T: ~Copyable>: ~Copyable { case y(T), n }
extension Mb27: Copyable where T: Copyable {}
func runGenericNcopy() { do { let u = Un27(NC27()); print(u.v.a, MemoryLayout<Un27<NC27>>.size) }; let m = Mb27.y(3); print(type(of: m), m); print(Mb27<NC27>.self, Un27<Int>.self) }

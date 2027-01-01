class A { func a() {}; func b() {} }
extension A { class Ex { func e() {}; var p = 1; func l() {} } ; class Ey: A { override func a() {}; func n() {} } }
struct T<X> {}
extension T { class Ez { func e(_ x: X) {} } }
extension T where X == Int { class Ew { func e(_ x: X) {} } }

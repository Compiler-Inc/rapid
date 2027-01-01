class R1 { class R2 { class R3 { func deep() {} ; class R4: R3 { override func deep() {} } } } }
extension R1.R2.R3 { class Ex { func e() {}; var p = 1 } ; func notAslot() {} }
class X { class Y: Z {} ; class W: X { func q() {} } }
class Z: X { func z() {} }
struct Tree { class Node { func a() {} }; class Leaf: Node { override func a() {} } }

class A9 { var a = 1; let s = "s" }
class B9: A9 { var b: [Int] = [1, 2]; weak var w: A9? ; unowned(unsafe) var u: A9; unowned var n: A9; init(_ x: A9) { u = x; n = x; super.init(); w = x } }
func runMirrorClass() {
    let x = A9(), b = B9(x)
    let m = Mirror(reflecting: b)
    print(m.subjectType, m.children.map { $0.label ?? "-" })
    for c in m.children { print(type(of: c.value)) }
    print(m.superclassMirror!.children.map { "\($0.label!)=\($0.value)" }, m.superclassMirror!.superclassMirror == nil)
    print(b, x)
}

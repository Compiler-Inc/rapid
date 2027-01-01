class Base15<A, B> { var a: A; var b: B; init(a: A, b: B) { self.a = a; self.b = b } }; class Mid15<X>: Base15<X, [X]> { var m: X?; init(x: X) { m = x; super.init(a: x, b: [x]) } }; final class Leaf15: Mid15<Int8> { var l = 1.5 }
func valuesTwoGenericMixed() -> [Any] { [Leaf15(x: 1), Mid15(x: "s")] }
func typesTwoGenericMixed() -> [Any.Type] { [Leaf15.self, Mid15<Bool>.self] }

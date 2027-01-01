class A3 { var a = 1; let s = "s" }; final class B3: A3 { var b: [Int] = [1, 2] }
func valuesClassPlain() -> [Any] { [A3(), B3()] }
func typesClassPlain() -> [Any.Type] { [A3.self, B3.self] }

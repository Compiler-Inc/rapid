import Foundation
func dump(_ c: AnyClass) -> String { var out: [String] = []; for (k, s) in [(c, "-"), (object_getClass(c)!, "+")] as [(AnyClass, String)] { var n: UInt32 = 0; if let l = class_copyMethodList(k, &n) { for i in 0..<Int(n) { out.append(s + NSStringFromSelector(method_getName(l[i]))) }; free(l) } }; return out.sorted().joined(separator: " ") }
print(dump(C.self)); print(dump(D.self)); print(C() ≠ C(), C() == C(), √C(), C()′, D() ≠ D(), D() + D())

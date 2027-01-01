import Foundation
class A { var n = 1; let k = 2; var f: (() -> Void)?; deinit { let x: String = n; print("a", n); foo(); n = 3; k = 4; f?(); f = nil; let s = self.n + k; _ = s; if n > 1 { return }; print(self) } }
struct F: ~Copyable { var n = 1; deinit { print(n, self.n); n = 4 } }
struct G<T>: ~Copyable where T: Hashable { let t: T; deinit { print(t.hashValue); throw E.a } }
enum E: Error { case a }
actor Ac { var n = 1; deinit { print(n); n = 2 }; func go() {} }
@MainActor class M { var n = 1; var t: Timer?; deinit { print(n) }; func go() {} ; class Inner { deinit { print("x") } } }
@MainActor class M2 { var n = [1]; isolated deinit { n.append(2); go(); print(n) }; func go() {} }
class NC { var o: NSObjectProtocol?; deinit { if let o { NotificationCenter.default.removeObserver(o) }; NotificationCenter.default.removeObserver(self) } }
class S: A { deinit { super.n = 2; n += 1; defer { n = 0 }; return 1 } }

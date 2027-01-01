import Foundation
private class NE: NSError, @unchecked Sendable { deinit { print("-NE") } }
@objc private protocol Th { func go(_ x: AnyObject) throws }
private class T: NSObject, Th { func go(_ x: AnyObject) throws { throw NE(domain: "d", code: 1) } }
private final class O: NSObject { let n: String; init(_ n: String) { self.n = n }; deinit { print("-O\(n)") } }
func objects() { let t: any Th = T()
    print("# 16"); autoreleasepool { try? t.go(O("a")) }; print("o")
    print("# 18"); autoreleasepool { do { try t.go(O("c")) } catch _ { print("in") }; print("o") }
    print("# 19"); autoreleasepool { do { try T().go(O("d")) } catch _ { print("in") }; print("o") }
}

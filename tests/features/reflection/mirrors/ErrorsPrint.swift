import Foundation
enum E5: Error { case a, b(Int), c(why: String) }
struct S5: Error { var code = 3 }
struct L5: LocalizedError { var errorDescription: String? { "loc" } }
final class C5: Error, @unchecked Sendable {}
enum I5: Int, Error { case x = 7 }
func runErrorsPrint() { let es: [any Error] = [E5.a, E5.b(1), E5.c(why: "w"), S5(), L5(), I5.x]; for e in es { print(e, "\(e)", type(of: e), (e as NSError).domain, (e as NSError).code, e._domain, e._code, e.localizedDescription) }; print(type(of: C5() as Error)); debugPrint(E5.c(why: "z")); do { throw E5.b(2) } catch E5.b(let n) { print(n) } catch {} ; print(Result<Int, E5>.failure(.a)) }

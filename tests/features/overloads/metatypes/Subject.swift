protocol P {}
protocol Q: P {}
class A: P {}
class B: A {}
struct S: Q {}
func a(_ x: Any.Type) -> Int { 1 }
func a(_ x: any P.Type) -> Int { 2 }
func b(_ x: any P.Type) -> Int { 1 }
func b<T>(_ x: T.Type) -> Int { 2 }
func c(_ x: A.Type) -> Int { 1 }
func c(_ x: AnyObject.Type) -> Int { 2 }
func d(_ x: AnyClass) -> Int { 1 }
func d(_ x: Any) -> Int { 2 }
func e(_ x: Any.Type?) -> Int { 1 }
func e(_ x: Any) -> Int { 2 }
func g(_ x: any P.Type, _ y: Any) -> Int { 1 }
func g(_ x: S.Type, _ y: Int?) -> Int { 2 }
func h(_ x: [Any.Type]) -> Int { 1 }
func h<T>(_ x: [T]) -> Int { 2 }
func run() {
    print(a(S.self), b(S.self), c(B.self), d(B.self), e(S.self), g(S.self, 1), b(B.self), c(A.self), a(Int.self), b(Int.self))
}

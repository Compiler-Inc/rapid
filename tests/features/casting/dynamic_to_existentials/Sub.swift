protocol P { var n: Int { get } }; struct S: P { var n = 1 }; class C {}; class D: C, P { var n = 2 }; protocol Q: AnyObject {}; final class R: D, Q {}
func anyToP(_ x: Any) -> (any P)? { x as? any P }
func cToP(_ x: C) -> (any P)? { x as? any P }
func pToS(_ x: any P) -> S? { x as? S }
func pToC(_ x: any P) -> C? { x as? C }
func pToO(_ x: any P) -> AnyObject? { x as? AnyObject }
func pToPQ(_ x: any P) -> (any P & Q)? { x as? any P & Q }
func cToCP(_ x: C) -> (C & P)? { x as? C & P }
func cToD(_ x: C) -> D? { x as? D }
func oToQ(_ x: AnyObject) -> (any Q)? { x as? any Q }
func anyTo(_ x: Any) -> [any P]? { x as? [any P] }
func vals() -> [any P] { [S(), D(), R()] }
func cs() -> [C] { [C(), D(), R()] }

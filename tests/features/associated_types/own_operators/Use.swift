func f1<T: V1>(_ a: T) -> T { -a }
func f2(_ a: I1) -> I1 { -a }
func f3<T: V2>(_ a: T) -> T { -a }
func f4<T: V3>(_ a: T) -> T { -a }
func f5<T: V4>(_ a: T) -> T { a * 2 }
func f6<T: V5>(_ a: T, _ k: T.N) -> T { a * k }
func f7<T: V6>(_ a: T, _ k: T.N) -> T { a * k }

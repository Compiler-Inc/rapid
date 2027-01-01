prefix operator +++
postfix operator +++
protocol A { prefix static func +++ (x: Self) -> Int }
struct A1: A { postfix static func +++ (x: A1) -> Int { 1 } }
struct A2: A { postfix static func +++ (x: A2) -> Int { 1 }; prefix static func +++ (x: A2) -> Int { 2 } }
protocol B { associatedtype E; static func + (a: Self, b: E) -> Self }
struct B1: B { static func + (a: B1, b: Int) -> B1 { a } }
struct B2: B { typealias E = Int; static func + (a: B2, b: Int) -> B2 { a } }

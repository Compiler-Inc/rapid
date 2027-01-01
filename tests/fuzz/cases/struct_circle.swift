// fuzz: error
struct A { var b: B }
struct B { var a: A }
func f(_ a: A) -> B { a.b }

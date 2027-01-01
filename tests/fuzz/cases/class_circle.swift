// fuzz: error
class A: B {}
class B: A { func f() {} }
func f(_ a: A) { a.f() }

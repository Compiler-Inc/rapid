// fuzz: error
protocol P {}
struct S { var b: some P { b }
  subscript(i: Int) -> some P { self[i] } }

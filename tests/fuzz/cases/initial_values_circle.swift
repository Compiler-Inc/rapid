// fuzz: error
let a = b
let b = a
struct S { var x = S().y; var y = S().x }

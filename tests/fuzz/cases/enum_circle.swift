// fuzz: error
enum E { case a(E), b }
func f() -> E { .b }

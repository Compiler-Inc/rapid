protocol Shape { func area() -> Int }
struct Square: Shape { func area() -> Int { return 4 } }
func shape() -> some Shape { return Square() }

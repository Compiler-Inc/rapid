protocol Local { func hi() -> String }
extension Row: Local { func hi() -> String { name } }
extension Shape: Local { func hi() -> String { "shape" } }
func run() { let a: [any Local] = [Row(id: 1, name: "a"), Shape()]; for x in a { print(x.hi()) } }

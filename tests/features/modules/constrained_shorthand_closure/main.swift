import Models
func add(_ x: Int) -> Int { x + 1 }
let result = visit(.begin, .finish) { route in
    add(route.count)
}
print(result)

struct Machine: ~Copyable {
    let offset: Int
    func step(_ x: Int) -> Int { x + offset }
    func run(_ values: [Int]) -> Int {
        func apply(_ x: Int) -> Int {
            step(x)
        }
        var total = 0
        for v in values {
            total += apply(v)
        }
        return total
    }
}
let m = Machine(offset: 10)
print(m.run([1, 2, 3]))

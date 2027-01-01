struct Many {
    func list() -> [Int] { [1] }
    func list() -> Set<Int> { [1] }
}
let many = Many()
let one = many.list().randomElement()
let two = many.list().count
let none = many.list().uppercased()
let base = [1].reversed().base

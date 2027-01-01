struct Item { let v: Int }
struct Step { func apply(_ x: Item) -> Item { Item(v: x.v + 1) } }
func run(_ steps: [Step], _ opt: Item?) -> Int {
    var cur: Item!
    if let x = opt { cur = x } else { return -1 }
    let out = steps.reduce(cur) { $1.apply($0) }
    return out.v
}
print(run([Step(), Step()], Item(v: 10)))

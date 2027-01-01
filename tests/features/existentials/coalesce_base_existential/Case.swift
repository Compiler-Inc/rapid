protocol Root { var id: Int { get } }
protocol Left: Root {}
protocol Right: Root {}

struct A: Left { let id: Int }
struct B: Right { let id: Int }

struct Pair {
    let first: (any Left)?
    let second: (any Right)?
    var chosen: any Root {
        self.first ?? self.second!
    }
}

func run() {
    let p1 = Pair(first: A(id: 1), second: B(id: 2))
    let p2 = Pair(first: nil, second: B(id: 2))
    print(p1.chosen.id, p2.chosen.id)
}

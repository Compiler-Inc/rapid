nonisolated(unsafe) var visits: [Int] = []

struct Entry: Equatable {
    let id: Int
    static func == (a: Self, b: Self) -> Bool {
        visits.append(a.id * 10 + b.id)
        return (a.id & 1) == (b.id & 1)
    }
}

@inline(never)
func accepts<S: Sequence, P: Sequence>(_ outer: S, _ part: P) -> Bool
where S.Element == P.Element, S.Element: Equatable {
    outer.starts(with: part)
}

@inline(never)
func bounds<S: Sequence>(_ all: S) -> (S.Element?, S.Element?) where S.Element: Comparable {
    (all.min(), all.max())
}

let a: ContiguousArray = [3, -4, 6, 9]
let b: ContiguousArray = [3, -4, 6]
precondition(accepts(a, b) && !accepts(b, a))
precondition(accepts(a, ContiguousArray<Int>()))
precondition(!accepts(a, [3, 4]))
let ends = bounds(a)
precondition(ends.0 == -4 && ends.1 == 9)

let xs: ContiguousArray = [Entry(id: 1), Entry(id: 4), Entry(id: 9)]
let ys: ContiguousArray = [Entry(id: 5), Entry(id: 2), Entry(id: 8)]
precondition(!accepts(xs, ys))
precondition(visits == [15, 42, 98])
visits = []
precondition(!accepts(ys, xs))
precondition(visits == [51, 24, 89])
visits = []
precondition(accepts(xs, [Entry(id: 7)]))
precondition(visits == [17])
print(visits)

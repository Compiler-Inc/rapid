import Foundation

func chain(_ c: Call?) -> [Bool] {
    [c?.phase == .idle, c?.phase != .done, c?.tab == .chat, c?.tab != .home, c?.tag?.id == "a", c?.tag?.rank == 1]
}

func choices(_ c: Call?, _ shown: Tab?) -> Int {
    let far = c?.phase == .done ? 1 : 2
    let near = shown != .chat && c != nil && c?.tab != .trips
    switch c?.phase {
    case .running(let n) where c?.tab == .home: return n + far
    case let p? where p != .idle: return near ? 5 : 6
    default: return far == 2 && near ? 7 : 8
    }
}

func pick(_ list: [Tag], _ id: String?, _ rank: Int?) -> [Int] {
    var out: [Int] = []
    for t in list where t.id == id { out.append(t.rank) }
    out.append(contentsOf: list.filter { $0.rank == rank }.map(\.rank))
    if let found = list.first(where: { $0.id == id }) { out.append(found.rank * 10) }
    guard let id, id == list.last?.id else { return out }
    return out + [-1]
}

func scaled(_ lat: Double, _ part: CGFloat) -> [Double] {
    [lat * .pi / 180, -.pi + lat, lat == .zero ? 1 : 0, Double(part * .pi)]
}

func objects(_ a: Card, _ b: Card?, _ m: Money, _ n: Money) -> [Bool] {
    [a == b, b == a, a != b, b == nil, a === b, m == 3, m < n, n < m, max(m.cents, n.cents) == n.cents]
}

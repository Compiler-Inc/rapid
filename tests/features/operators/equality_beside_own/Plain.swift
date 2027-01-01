import Foundation

func plain(_ a: Int, _ b: Int?, _ s: String, _ t: String?) -> [Bool] {
    [a == 3, a != 3, b == 3, b != a, a == b, b == nil, nil != b, s == "x", t == "x", s == t, t != s, t == nil]
}

func enums(_ p: Phase, _ q: Phase?, _ t: Tab, _ u: Tab?) -> [Bool] {
    [p == .idle, p != .running(12), q == .done, q != .running(5), q == p, p == q, t == .chat, t != .home,
     u == .chat, u != .trips, u == t, t == u, u == nil]
}

func tags(_ a: Tag, _ b: Tag?, _ list: [Tag], _ ids: [String]?) -> [Bool] {
    [a == b, b == a, a != b, list == [a], list.first == a, ids == ["x"], ids?.first == a.id, a.id == ids?.last]
}

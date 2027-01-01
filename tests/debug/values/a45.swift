enum Big { case one(Int, String), two([Int]), three }
func f(_ b: Big?) -> Int { guard let b else { return -1 }; if case .one(let n, let s) = b { let c = s.count; return n + c }; if case let .two(xs) = b { let k = xs.count; return k }; return 0 }
@main struct M { static func main() { print(f(nil), f(.one(1, "ab")), f(.two([1])), f(.three)) } }

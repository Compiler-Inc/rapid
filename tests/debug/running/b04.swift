import Darwin
enum Shape { case circle(Double), rect(w: Double, h: Double), empty
  var area: Double { switch self { case .circle(let r): let a = r * r * 3; sync(); return a
    case .rect(let w, let h): sync(); return w * h
    case .empty: sync(); return 0 } } }
@main struct M { static func main() { let all: [Shape] = [.circle(1), .rect(w: 2, h: 3), .empty]; for s in all { print(s.area) } } }

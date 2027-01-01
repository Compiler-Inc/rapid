// Optional conforms to protocols of this file: always, and where what it wraps does.
protocol Marked {}
protocol Shown { func show() -> String }
extension Optional: Marked {}
extension Optional: Shown where Wrapped: Shown { func show() -> String { map { "some " + $0.show() } ?? "none" } }

struct Plain { var a = 1 }
struct Card: Shown { var n = 2; func show() -> String { "card \(n)" } }

func marked(_ x: Int??) -> String { "\(x is any Marked) \(String(reflecting: x as? any Marked)) \(String(reflecting: x as? (any Marked)?))" }
func shown(_ x: Card?) -> String { (x as? any Shown)?.show() ?? "no" }
func hidden(_ x: Plain?) -> String { (x as? any Shown)?.show() ?? "no" }
func generic<T>(_ x: T?) -> Bool { x is any Marked }
func force(_ x: Card?) -> String { (x as! any Shown).show() }

enum E { case row(Row), key(Key, Kind), none }
func f(_ e: E) -> String { switch e { case .row(let r): r.name; case .key(_, let k): k.rawValue; case .none: "-" } }
func run() { print(f(.row(Row(id: 1, name: "n"))), f(.key(Key(a: 1, b: "b"), .b)), f(.none)) }

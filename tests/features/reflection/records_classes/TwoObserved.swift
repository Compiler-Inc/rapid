struct O18 { var a = 1 { didSet {} }; var b: Int { 2 }; static var s: Int { 3 }; var c = 4 { willSet {} } }
func valuesTwoObserved() -> [Any] { [O18()] }
func typesTwoObserved() -> [Any.Type] { [O18.self] }

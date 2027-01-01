func points(_ numbers: [Int]) -> [Point] { numbers.map(Point.init) }
func strings(_ numbers: [Int]) -> [String] { numbers.map(String.init) }
func text(_ all: [Substring]) -> [String] { all.map(String.init) }
func boxes<T>(_ all: [T]) -> [Box<T>] { all.map(Box.init) }
func checked(_ numbers: [Int]) throws -> [Int] { try numbers.map(Checked.init).map(\.n) }

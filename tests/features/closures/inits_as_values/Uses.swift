func nodes() -> [Int] { [1, 2, 3].map(Node.init).map { $0.id } }

func maker() -> (Int) -> Node { Node.init }

func evens() -> [Int] { [1, 2, 3, 4].compactMap(Even.init).map { $0.half } }

func wrapped() -> [[String]] { ["a", "b"].map(Wrapped.init).map { $0.all } }

func apply(_ make: (Int, Int) -> Point) -> Point { make(3, 4) }

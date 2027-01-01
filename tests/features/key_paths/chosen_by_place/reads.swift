func text(_ grid: Grid) -> String { grid[keyPath: \.[1]] }
func number(_ grid: Grid) -> Int { grid[keyPath: \.[2]] }
func flag(_ grid: Grid) -> Bool { grid[keyPath: \.[row: 1]] }
func boxed(_ grid: Grid) -> Any { grid[keyPath: \.first] }
func maybe(_ grid: Grid) -> Int? { grid[keyPath: \.first] }

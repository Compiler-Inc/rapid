let spare: Int? = 40

func orBackup(_ a: Int?, _ b: Int) -> Int { return a ?? b }
func orOne(_ a: Int?, _ b: Int) -> Int { return a ?? 1 }
func spareOr(_ a: Int?, _ b: Int) -> Int { return spare ?? b }
func opened(_ a: Int?) -> Int { return a! }
func openedSpare(_ a: Int?) -> Int { return spare! }

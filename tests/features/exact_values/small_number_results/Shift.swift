func left(_ n: UInt8, _ by: Int) -> Bool { return n << by == 240 }
func right(_ n: Int8, _ by: Int) -> Bool { return n >> by == -1 }
func leftSigned(_ n: Int16, _ by: Int) -> Bool { return n << by == -32768 }
func rightWide(_ n: UInt64, _ by: Int) -> Bool { return n >> by == 1 }
func sumWide(_ n: UInt64) -> Bool { return n + 5 > n * 3 }

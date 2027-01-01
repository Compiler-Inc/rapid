func next(_ n: Int8) -> Int8 { return n + 1 }
func from100(_ n: Int8) -> Int8 { return 100 - n }
func twice(_ n: UInt8) -> UInt8 { return n &* 2 }
func wrap(_ n: Int16) -> Int16 { return n &+ 1 }
func half(_ n: Int32) -> Int32 { return n / 2 }
func rest(_ n: UInt16) -> UInt16 { return n % 1000 }
func negated(_ n: Int8) -> Int8 { return -n }
func flipped(_ n: UInt8) -> UInt8 { return ~n }

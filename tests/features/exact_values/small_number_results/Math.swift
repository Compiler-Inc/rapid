func next(_ n: Int8) -> Bool { return n + 1 == -127 }
func from100(_ n: Int8) -> Bool { return 100 - n == 127 }
func twice(_ n: UInt8) -> Bool { return n &* 2 == 144 }
func wrap(_ n: Int16) -> Bool { return n &+ 1 == -32768 }
func half(_ n: Int32) -> Bool { return n / 2 == -3 }
func rest(_ n: UInt16) -> Bool { return n % 1000 == 535 }
func negated(_ n: Int8) -> Bool { return -n == -127 }
func flipped(_ n: UInt8) -> Bool { return ~n == 240 }
func product(_ n: UInt32) -> Bool { return n * 2 == 4_000_000_000 }

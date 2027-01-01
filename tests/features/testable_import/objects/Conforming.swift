@testable import Lib

struct Fixed: Clock { func now() -> Int { 5 } }

func conforming() { print(Stamp(clock: Fixed()).text()) }

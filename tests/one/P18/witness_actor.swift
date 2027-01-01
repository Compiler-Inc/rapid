// The source of witness_actor.tt: witnesses that belong to an actor, and who goes there.
protocol R { func a() async -> Int; func b() async -> Int }
@globalActor actor A: GlobalActor { static let shared = A() }
@A class MC: R { func a() async -> Int { 1 }; func b() -> Int { 2 } }
actor Own: R { func a() async -> Int { 1 }; func b() -> Int { 2 } }
@A protocol Same { func s() -> Int; func t() async -> Int }
@A struct There: Same { func s() -> Int { 1 }; func t() -> Int { 1 } }
protocol Plain { func p() -> Int; func q() async -> Int }
@A struct Checked: @preconcurrency Plain { func p() -> Int { 1 }; func q() -> Int { 1 } }
@A struct With: @A Plain { func p() -> Int { 1 }; func q() -> Int { 1 } }

func far() async -> Int { (await updates) * plain[0] + made }
@MainActor func near(_ s: S) -> Int { updates + plain.count + s.n + s.h + S.m }

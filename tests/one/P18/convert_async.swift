// The source of convert_async.tt.
func noni(_ f: nonisolated(nonsending) @escaping (Int) async -> Int) -> @concurrent (Int) async -> Int { f }
func noni2(_ f: @concurrent @escaping (Int) async -> Int) -> nonisolated(nonsending) (Int) async -> Int { f }

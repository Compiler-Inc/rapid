extension Station: CustomStringConvertible {
    nonisolated var description: String { "Station \(tag)" }
    nonisolated var upper: String { tag.uppercased() }
}

func length(_ station: Station) -> Int { station.tag.count }
func all(_ station: Station) async -> Int { await station.visits + station.tag.count }

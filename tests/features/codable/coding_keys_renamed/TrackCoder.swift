import Foundation

func trackText(_ track: Track) throws -> String {
    let encoder = JSONEncoder()
    encoder.outputFormatting = [.sortedKeys]
    return String(decoding: try encoder.encode(track), as: UTF8.self)
}

func loadTrack(_ text: String) throws -> Track {
    var track = try JSONDecoder().decode(Track.self, from: Data(text.utf8))
    track.isLoaded = true
    return track
}

func keyNames() -> [String] {
    let keys: [Track.CodingKeys] = [.id, .title, .seconds, .plays]
    return keys.map { $0.stringValue }
}

func isKnownKey(_ name: String) -> Bool {
    return Track.CodingKeys(stringValue: name) != nil
}

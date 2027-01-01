import SwiftUI

struct Entry: Equatable, Hashable, Codable {
    var id: Int
    var title: String
}

func summaries(_ all: [Entry]) -> [String] {
    all.map { Card(title: $0.title, lines: $0.id).summary }
}

#Preview {
    Text(verbatim: "model")
}

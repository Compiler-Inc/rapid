import SwiftUI

struct Cell: View {
    let title: String
    let width: CGFloat

    var body: some View {
        Color.red
            .frame(width: width, height: 5)
            .preference(key: WidestKey.self, value: width)
            .preference(key: TitlesKey.self, value: [title])
    }
}

struct Column: View {
    let cells: [Cell]

    var widest: CGFloat { combined(WidestKey.self, cells.map { $0.width }) }
    var titles: [String] { combined(TitlesKey.self, cells.map { [$0.title] }) }

    var body: some View {
        VStack(spacing: 0) {
            ForEach(cells.indices, id: \.self) { index in
                cells[index]
            }
        }
    }
}

func combined<Key: PreferenceKey>(_ key: Key.Type, _ values: [Key.Value]) -> Key.Value {
    var result = Key.defaultValue
    for value in values {
        Key.reduce(value: &result) { value }
    }
    return result
}

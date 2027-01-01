import SwiftUI

struct Badge: View {
    let isNew: Bool

    var body: some View {
        Color.black
            .frame(width: 8, height: 6)
            .foregroundStyle(.red)
            .background(.blue)
            .foregroundColor(isNew ? .red : .primary)
    }
}

struct Dot: View {
    var body: some View {
        Circle().fill(.green).frame(width: 12, height: 12).background(.thinMaterial)
    }
}

struct Plate: View {
    var body: some View {
        RoundedRectangle(cornerRadius: 4).fill(Color.gray).foregroundStyle(.secondary, .tertiary)
            .frame(width: 20, height: 10)
    }
}

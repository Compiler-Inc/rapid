import SwiftUI

private struct GapKey: EnvironmentKey {
    static let defaultValue: CGFloat = 4
}

struct Density: Equatable {
    var rows: Int
    var label: String
}

private struct DensityKey: EnvironmentKey {
    static let defaultValue = Density(rows: 2, label: "regular")
}

extension EnvironmentValues {
    var gap: CGFloat {
        get { self[GapKey.self] }
        set { self[GapKey.self] = newValue }
    }

    var density: Density {
        get { self[DensityKey.self] }
        set { self[DensityKey.self] = newValue }
    }
}

extension View {
    func density(rows: Int, label: String) -> some View {
        environment(\.density, Density(rows: rows, label: label))
    }
}

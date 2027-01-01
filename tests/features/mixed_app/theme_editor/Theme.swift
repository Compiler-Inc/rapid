import Combine
import Foundation
import SwiftUI

struct Theme: Codable, Equatable {
    var name = "plain"
    var spacing: Double = 6
    var corner: Corner = .square
    var bars: [Int] = [30, 10]

    enum Corner: Codable, Equatable {
        case square
        case cut(Double)
    }
}

private struct ThemeKey: EnvironmentKey {
    static let defaultValue = Theme()
}

extension EnvironmentValues {
    var theme: Theme {
        get { self[ThemeKey.self] }
        set { self[ThemeKey.self] = newValue }
    }
}

@MainActor
final class ThemeModel: ObservableObject {
    @Published var theme = Theme()
    private var history: [Data] = []

    var undoCount: Int { history.count }

    func change(_ edit: (inout Theme) -> Void) throws {
        history.append(try JSONEncoder().encode(theme))
        edit(&theme)
    }

    func undo() throws -> Bool {
        guard let last = history.popLast() else { return false }
        theme = try JSONDecoder().decode(Theme.self, from: last)
        return true
    }
}

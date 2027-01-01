import SwiftUI

struct Theme: Equatable {
    var name = "plain"
    var depth = 1
}

extension EnvironmentValues {
    @Entry var theme = Theme()
    @Entry var columns: Int = 2
    @Entry var title: String?
    @Entry var action: @Sendable (Int) -> Int = { $0 + 1 }
}

extension Transaction {
    @Entry var isQuiet = false
}

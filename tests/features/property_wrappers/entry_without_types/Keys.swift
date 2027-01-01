import SwiftUI

struct Action: Sendable {
    var name: String
    let run: @Sendable (Int) -> Int
    init(name: String = "none", run: @escaping @Sendable (Int) -> Int) {
        self.name = name
        self.run = run
    }
}

extension EnvironmentValues {
    @Entry var insets = EdgeInsets()
    @Entry var action = Action { $0 + 1 }
    @Entry var depth = 3
    @Entry var note: String?
}

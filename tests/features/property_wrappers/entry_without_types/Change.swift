import SwiftUI

func deeper(_ values: EnvironmentValues) -> EnvironmentValues {
    var copy = values
    copy.depth += 2
    copy.insets.top = 8
    copy.action = Action(name: "double") { $0 * 2 }
    copy.note = "set"
    return copy
}

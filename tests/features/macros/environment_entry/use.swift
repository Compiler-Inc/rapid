import SwiftUI

func changed() -> EnvironmentValues {
    var values = EnvironmentValues()
    values.theme.name = "dark"
    values.columns += 3
    values.title = "Home"
    values.action = { $0 * 10 }
    return values
}

func shown(_ v: EnvironmentValues) -> String {
    "\(v.theme.name) \(v.theme.depth) \(v.columns) \(v.title ?? "none") \(v.action(4))"
}

func quiet(_ on: Bool) -> Bool {
    var t = Transaction()
    t.isQuiet = on
    return t.isQuiet
}

import SwiftUI

let plain = EnvironmentValues()
let changed = deeper(plain)
for values in [plain, changed] {
    print(values.depth, values.insets.top, values.action.name, values.action.run(20), values.note ?? "no note")
}

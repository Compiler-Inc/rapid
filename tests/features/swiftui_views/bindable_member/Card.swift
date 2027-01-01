import Observation
import SwiftUI

@Observable final class Model {
    var count = 0
}

struct Card: View {
    @Bindable var model: Model
    let isLive: Bool

    var body: some View { Text(isLive ? "live" : "still") }
    var binding: Binding<Int> { $model.count }
}

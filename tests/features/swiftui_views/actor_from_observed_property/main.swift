import SwiftUI

final class DataModel: ObservableObject {}

struct Pane: View {
    @ObservedObject var model: DataModel
    let id: Int
    init(id: Int) {
        self.model = DataModel()
        self.id = id
    }
    var body: some View { Text(String(id)) }
}

func make() -> Pane { Pane(id: 4) }
print(make().id)

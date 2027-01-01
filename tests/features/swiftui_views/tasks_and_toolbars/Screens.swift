import SwiftUI

struct Screens: Scene {
    var body: some Scene {
        WindowGroup { Page(id: 1) }
        WindowGroup("second") { Page(id: 2) }
        WindowGroup(id: "third") { Color.red }
    }
}

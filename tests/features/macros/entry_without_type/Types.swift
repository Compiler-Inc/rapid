import SwiftUI

enum Place: Equatable { case drawer(Int), page }
extension EnvironmentValues {
    @Entry var bleed = EdgeInsets()
    @Entry var place = Place.drawer(2)
    @Entry var act: (@MainActor () -> Void)?
    @Entry var level: Int = 3
}

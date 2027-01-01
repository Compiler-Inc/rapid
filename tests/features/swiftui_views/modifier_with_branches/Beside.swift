import SwiftUI

struct Beside: ViewModifier {
    func body(content: Content) -> some View {
        content
        Color.blue
    }
}

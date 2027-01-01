import SwiftUI

struct SpacingControl: View {
    @Binding var spacing: Double

    func nudge(_ amount: Double) {
        spacing = max(0, spacing + amount)
    }

    var body: some View {
        Color.black.frame(width: 44, height: 4)
    }
}

struct ThemeEditor: View {
    @ObservedObject var model: ThemeModel

    var control: SpacingControl {
        SpacingControl(spacing: $model.theme.spacing)
    }

    var body: some View {
        ThemedStack {
            control
        }
        .environment(\.theme, model.theme)
    }
}

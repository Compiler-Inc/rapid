import SwiftUI

struct ActionBar: View {
    let onSave: () -> Void
    let onUndo: () -> Void

    var body: some View {
        HStack(spacing: 11) {
            Button(action: onSave) {
                Color.green
            }
            .buttonStyle(.chip)
            Button(action: onUndo) {
                Color.red
            }
            .buttonStyle(.chip(height: 31))
        }
    }
}

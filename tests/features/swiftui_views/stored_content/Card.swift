import SwiftUI

struct Card<Content: View>: View {
    var spacing: CGFloat = 0
    @ViewBuilder let content: Content

    var body: some View {
        VStack(spacing: spacing) { content }
    }
}

struct Lazy<Header: View, Content: View>: View {
    @ViewBuilder let header: Header
    @ViewBuilder let content: () -> Content

    var body: some View {
        VStack(spacing: 0) {
            header
            content()
        }
    }
}

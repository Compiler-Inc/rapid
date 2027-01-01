import SwiftUI

struct Card<Content: View>: View {
    let inset: CGFloat
    let title: String
    private let content: Content

    init(title: String, inset: CGFloat = 8, @ViewBuilder content: () -> Content) {
        self.title = title
        self.inset = inset
        self.content = content()
    }

    var contentName: String {
        String(describing: Content.self)
    }

    var body: some View {
        VStack(spacing: 1) {
            content
        }
        .padding(inset)
    }
}

struct SplitRow<Leading: View, Trailing: View>: View {
    @ViewBuilder var leading: () -> Leading
    @ViewBuilder var trailing: () -> Trailing

    var body: some View {
        HStack(spacing: 13) {
            leading()
            trailing()
        }
    }
}

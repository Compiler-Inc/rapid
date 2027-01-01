import SwiftUI

struct Badge: View {
    var count = 1
    var body: some View { Text("badge \(count)") }
}

private struct Hidden: View {
    var body: some View { Text("hidden") }
}

struct Bordered: PreviewModifier {
    func body(content: Content, context: Void) -> some View { content.border(.red) }
}

#Preview { Badge() }

#Preview("Named", traits: .fixedLayout(width: 30, height: 40), .sizeThatFitsLayout) {
    let count = 2
    Badge(count: count)
}

#Preview(traits: .modifier(Bordered())) {
    @Previewable @State var numbers = [1, 2]
    @Previewable @FocusState var focused: Bool
    let most = numbers.count
    if most > 1 { Badge(count: most) } else { Text("few") }
    ForEach(numbers, id: \.self) { n in Badge(count: n).focused($focused) }
}

@available(macOS 14, iOS 17, *)
#Preview("Hidden") { VStack { Hidden(); Badge() }.padding() }

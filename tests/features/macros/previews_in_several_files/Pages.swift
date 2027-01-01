import SwiftUI

struct Page: View {
    let link: URL
    var body: some View { Text(link.path) }
}

#Preview("Late", traits: .fixedLayout(width: width, height: 20)) {
    let page = Page(link: link)
    page
}

private let link = URL(string: "https://example.com/page") ?? URL(filePath: "/")
private let width = CGFloat(30)

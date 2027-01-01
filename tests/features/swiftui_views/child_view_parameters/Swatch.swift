import SwiftUI

struct Swatch: View {
    let id: Int8
    var width: CGFloat
    var height: CGFloat = 14
    var label: String?
    var filled = true

    var area: Double { Double(width * height) }

    var caption: String {
        return "\(id) \(label ?? "plain") \(filled)"
    }

    var body: some View {
        Rectangle()
            .fill(filled ? Color.blue : Color.clear)
            .frame(width: width, height: height)
    }
}

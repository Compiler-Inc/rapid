import AppKit
import SwiftUI

enum Mood: String, CaseIterable { case calm, busy }

struct Tile: View {
    let mood: Mood
    var body: some View { Text(mood.rawValue) }
}

final class Panel: NSView {
    init(size: CGFloat) { super.init(frame: NSRect(x: 0, y: 0, width: size, height: size)) }
    required init?(coder: NSCoder) { nil }
}

#Preview("Moods", arguments: Mood.allCases) { mood in
    Tile(mood: mood)
}

#Preview("Numbers", traits: .fixedLayout(width: 50, height: 60), arguments: [1, 2, 3]) { count in
    let text = String(repeating: "x", count: count)
    Text(text)
}

#Preview("Panels", arguments: [10, 20.5]) { size in
    Panel(size: size)
}

import SwiftUI

// The module has an Image of its own, so that of the library needs its module's name. SwiftUI only exports it again. The
// library's declarations mention it too, here in the inits of Text and Label.
enum Image: String {
    case star, heart

    var symbol: String { rawValue + ".fill" }
}

struct Badge {
    let kind: Image
    var size = 12

    func title() -> Text { Text(kind.symbol) }

    func label() -> Label<Text, SwiftUI.Image> { Label(kind.rawValue, systemImage: kind.symbol) }

    func picture() -> SwiftUI.Image { SwiftUI.Image(systemName: kind.symbol) }

    func same(as other: Badge) -> Bool { picture() == other.picture() && title() == other.title() }
}

func badges() -> [String] {
    let star = Badge(kind: .star), heart = Badge(kind: .heart, size: 20)
    let plain = SwiftUI.Image(decorative: "x").renderingMode(.template)
    return [
        "\(star.same(as: star)) \(star.same(as: heart))",
        "\(type(of: star.picture())) \(type(of: star.label()))",
        "\(plain == SwiftUI.Image(decorative: "x").renderingMode(.template)) \(heart.size) \(heart.kind.symbol)",
    ]
}

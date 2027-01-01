struct Banner {
    var text: String
    var width: Int
    var border: Bool
    var margin: Double

    init(_ text: String = "untitled", width: Int = 80, border: Bool = false, margin: Double = 2.5) {
        self.text = text
        self.width = width
        self.border = border
        self.margin = margin
    }
}

final class Poster {
    let banner: Banner
    let copies: Int
    let note: String?

    init(banner: Banner = Banner(), copies: Int = 12, note: String? = nil) {
        self.banner = banner
        self.copies = copies
        self.note = note
    }
}

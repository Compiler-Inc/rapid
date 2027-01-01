protocol Paint { var coats: Int { get } }
struct Oil: Paint {
    var coats = 1
    func thicker() -> Oil { Oil(coats: coats + 1) }
    static func thick(_ coats: Int) -> Oil { Oil(coats: coats) }
}
extension Paint where Self == Oil {
    static var oil: Oil { Oil() }
    static func layers(_ count: Int) -> Oil { Oil(coats: count) }
}

func wall<P: Paint>(_ paint: P) -> String { "any paint" }
func wall(_ paint: Oil?) -> String { "oil" }

// With P? a leading dot says nothing about P.
func door<P: Paint>(_ paint: P?) -> String { "any paint" }
@_disfavoredOverload func door(_ paint: Oil?) -> String { "oil" }

func roof(_ paint: Oil) -> String { "sure" }
func roof(_ paint: Oil?) -> String { "maybe" }

func later<P: Paint>(_ make: () -> P?) -> Int { make()?.coats ?? 0 }

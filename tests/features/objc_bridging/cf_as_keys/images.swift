import CoreGraphics

final class Shelf {
    var images: [String: CGColorSpace] = [:]
    var order: [String] = []

    func store(_ image: CGColorSpace, for name: String) {
        if images[name] == nil { order.append(name) }
        images[name] = image
    }

    func holds(_ image: CGColorSpace?, at name: String) -> Bool { images[name] == image }
}

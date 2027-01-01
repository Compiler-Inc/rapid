import struct PhotosUI.PhotosPickerItem
import SwiftUI

final class Picked {
    var items: [PhotosPickerItem] = []
    func add(_ name: String) { items.append(PhotosPickerItem(itemIdentifier: name)) }
    func names() -> [String] { items.map { $0.itemIdentifier ?? "none" } }
}

extension PhotosPickerItem {
    var isKnown: Bool { itemIdentifier != nil }
}

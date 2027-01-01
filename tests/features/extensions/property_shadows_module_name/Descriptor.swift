import Foundation

struct Descriptor {
    enum Platform {
        case embedded
        case desktop
    }

    let os: Platform?
    let hasVendor: Bool
}

extension Descriptor.Platform {
    var isEmbedded: Bool { self == .embedded }
}

extension Descriptor {
    var isVendorEmbedded: Bool {
        hasVendor && (os?.isEmbedded ?? false)
    }

    var mappedEmbedded: Bool {
        os.map { $0.isEmbedded } ?? false
    }
}

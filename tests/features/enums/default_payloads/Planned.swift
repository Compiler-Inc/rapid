enum Planned: Hashable, Sendable {
    case refund
    case connect(provider: String)
    case credits

    var title: String {
        switch self {
        case .refund:
            "Refund"
        case .connect(let provider):
            provider
        case .credits:
            "Credits"
        }
    }

    var gap: String {
        switch self {
        case .refund:
            "Where the refund's button goes"
        case .connect(let provider):
            "Connecting \(provider), where its tile goes (12:34, 56:78)"
        case .credits:
            "Credits"
        }
    }
}

enum Unfinished { case credits, refund, unknown }

extension Planned {
    init?(_ page: Unfinished) {
        switch page {
        case .credits:
            self = .credits
        case .refund:
            self = .refund
        case .unknown:
            return nil
        }
    }
}

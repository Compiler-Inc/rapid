import Foundation

enum Link {
    case entry(key: String)
    case talk
    case talkAbout(String)
    case account, credits, rest
    case list(Int)

    init?(_ text: String, trimmed: Bool) {
        let parts = text.split(separator: "/").map { String($0) }
        guard let first = parts.last, !trimmed || first.count < 12 else { return nil }
        switch first {
        case "talk": self = .talk
        case "account": self = .account
        case "credits": self = .credits
        case "rest": self = .rest
        default:
            if let n = Int(first) { self = .list(n) } else { self = parts.count > 2 ? .entry(key: first) : .talkAbout(first) }
        }
    }
}

enum Goal {
    case page(Report?)
    case shelf(Unfinished)
    case kinds(Setting)
    case unknown
}

struct Taken {
    enum Opens { case history(EntryKey), report(Report) }
    var opens: Opens?
    var name: String
}

extension Page {
    init?(opened url: URL) {
        guard let link = Link(url.absoluteString, trimmed: true) else {
            return nil
        }
        self.init(link)
    }

    init(_ link: Link) {
        switch link {
        case .entry(let key):
            self = .entry(EntryKey(text: key))
        case .talk:
            self = .talk(question: nil)
        case .talkAbout(let text):
            self = .talk(.message(text, query: nil))
        case .account, .credits:
            self = Self.setting(link)
        case .list(let n):
            self = .item(Item(id: n))
        case .rest:
            self = .home
        }
    }

    private static func setting(_ link: Link) -> Page {
        switch link {
        case .credits:
            .settings(.credits)
        default:
            .settings(.account)
        }
    }

    init?(_ taken: Taken) {
        switch taken.opens {
        case .history(let key):
            self = .entry(key)
        case .report(let report):
            self = .report(report, name: taken.name)
        case .none:
            return nil
        }
    }

    init?(_ goal: Goal) {
        switch goal {
        case .page(let report):
            guard let report else { return nil }
            self = .report(report)
        case .kinds(.credits):
            self = .settings(.credits)
        case .kinds(.account):
            self = .settings(.account)
        case .shelf(.credits):
            self = .settings(.credits)
        case .shelf(let page):
            guard let planned = Planned(page) else {
                return nil
            }
            self = .planned(planned)
        case .unknown:
            return nil
        }
    }
}

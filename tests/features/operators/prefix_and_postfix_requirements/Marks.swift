prefix operator +++
postfix operator +++

protocol Marked {
    prefix static func +++ (x: Self) -> String
}

extension Marked {
    prefix static func +++ (x: Self) -> String { return "default before" }
    postfix static func +++ (x: Self) -> String { return "default after" }
}

protocol Framed {
    prefix static func +++ (x: Self) -> String
    postfix static func +++ (x: Self) -> String
}

/* Its operator is written after the value, so it does not answer the requirement. */
struct Tag: Marked {
    let text: String
    postfix static func +++ (x: Tag) -> String { return "\(x.text) after" }
}

struct Plain: Marked {}

struct Label: Framed {
    let text: String
    postfix static func +++ (x: Label) -> String { return "\(x.text) after" }
    prefix static func +++ (x: Label) -> String { return "before \(x.text)" }
}

struct Loose: Framed {
    var number = 1
}

postfix func +++ (x: Loose) -> String { return "global after \(x.number)" }
prefix func +++ (x: Loose) -> String { return "global before \(x.number)" }

final class Counter: Framed {
    var count = 0
    static prefix func +++ (x: Counter) -> String {
        x.count += 1
        return "counted before \(x.count)"
    }
    static postfix func +++ (x: Counter) -> String {
        x.count += 10
        return "counted after \(x.count)"
    }
}

protocol Bare {
    prefix static func +++ (x: Self) -> String
}

/* The operator behind the value counts as the inherited one in front of it. */
protocol Repeated: Bare {
    postfix static func +++ (x: Self) -> String
}

struct Twice: Repeated {
    postfix static func +++ (x: Twice) -> String { return "twice after" }
    prefix static func +++ (x: Twice) -> String { return "twice before" }
}

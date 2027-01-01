import Foundation

public extension Foundation.Bundle {
    static let pubTag: String = "from-pub-lib"
    var pubLabel: String { "pub-inst-lib" }
}

public func pubLibTag() -> String {
    Bundle.pubTag
}

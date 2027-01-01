import Foundation

extension Foundation.Bundle {
    static let tag: String = "from-lib"
}

func libTag() -> String {
    Bundle.tag
}

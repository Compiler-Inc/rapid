import Foundation
@objc public enum OE: Int { case a, b = 7 }
public func give(_ i: Int) -> OE { i == 0 ? .a : .b }

import Foundation
struct R43 { var r = NSRange(location: 1, length: 2); var p = CGPoint(x: 1, y: 2); var c = ComparisonResult.orderedAscending; var f: CGFloat = 2 }
func valuesCFields() -> [Any] { [R43()] }
func typesCFields() -> [Any.Type] { [R43.self, NSRange.self, ComparisonResult.self] }

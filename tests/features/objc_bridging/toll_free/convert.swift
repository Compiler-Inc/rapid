import AppKit
import CoreText

final class Fault: NSError, @unchecked Sendable {
    init(_ code: Int) { super.init(domain: "fault", code: code, userInfo: nil) }
    required init?(coder: NSCoder) { nil }
}

func toCore(_ x: NSString) -> CFString { x }
func toObject(_ x: CFString) -> NSString { x }
func fromBelow(_ x: NSMutableString) -> CFString { x }
func toAbove(_ x: CFMutableString) -> NSString { x }
func mutable(_ x: CFMutableString) -> NSMutableString { x }
func mutableBack(_ x: NSMutableString) -> CFMutableString { x }
func toRoot(_ x: CFString) -> NSObject { x }
func ofOwnClass(_ x: Fault) -> CFError { x }
func font(_ x: NSFont) -> CTFont { x }
func fontBack(_ x: CTFont) -> NSFont { x }
func wrapped(_ x: NSString) -> CFString? { x }
func mapped(_ x: CFString?) -> NSString? { x }
func twice(_ x: CFString) -> NSString?? { x }
func number(_ x: CFBoolean) -> NSNumber { x }
func failure(_ x: CFError) -> NSError { x }

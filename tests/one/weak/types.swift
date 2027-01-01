// Types, functions and conformances that are newer than the system the program is for. Compiled by the stock compiler.
import Foundation

@inline(never) func eq<T: Equatable>(_ a: T, _ b: T) -> Bool { a == b }
@inline(never) func name<T>(_ a: T.Type) -> String { "\(a)" }
@available(macOS 12.0, *) @inline(never) func style<T: FormatStyle>(_ a: T.Type) -> String { "\(a)" }
@inline(never) func part(_ a: Calendar.Component) -> String { "\(a)" }
@available(macOS 15.0, *) @inline(never) func partOf(_ a: Date) -> Calendar.Component { .dayOfYear }

import Foundation

typealias Build = PredicateExpressions
/* RegexBuilder makes a String a RegexComponent, but nothing here reads that module. */
func kind<T>(_ made: T) -> String { "\(T.self)" }
func literal() -> String { kind(Build.build_Arg("a")) }
func value(_ s: String) -> String { kind(Build.build_Arg(s)) }

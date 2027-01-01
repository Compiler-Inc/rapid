func makeUp() -> String { text(FloatingPointRoundingRule.up) }
func makeZero() -> String { text(FloatingPointRoundingRule.towardZero) }
func makeMonth() -> String { text(Calendar.Component.month) }
func makeChosen(_ a: Bool) -> String { text(a ? Calendar.Component.era : .timeZone) }
func round(_ a: Double) -> Double { a.rounded(.up) + a.rounded(.down) }
func ruleNumber(_ a: FloatingPointRoundingRule) -> Int { switch a { case .up: return 1; case .down: return 2; case .towardZero: return 3; default: return 4 } }
func isUp(_ a: FloatingPointRoundingRule) -> Bool { a == .up }
func ruleIf(_ a: FloatingPointRoundingRule) -> Bool { if case .awayFromZero = a { return true }; return false }
func partNumber(_ a: Calendar.Component) -> Int { switch a { case .month: return 1; case .timeZone: return 2; case .era: return 3; default: return 4 } }
func partMaybe(_ a: Calendar.Component?) -> Int { switch a { case .month?: return 1; case nil: return 2; default: return 3 } }
func makeKey(_ a: String) -> String { text(DecodingError.keyNotFound(Key(stringValue: a), context(a))) }
func makeType() -> String { text(DecodingError.typeMismatch(Int.self, context("made"))) }
func makeData(_ a: String) -> String { text(DecodingError.dataCorrupted(context(a))) }
func errorName(_ a: DecodingError) -> String { switch a { case .typeMismatch: return "type"; case .valueNotFound: return "value"; case .keyNotFound: return "key"; case .dataCorrupted: return "data"; @unknown default: return "other" } }
func errorText(_ a: DecodingError) -> String { switch a { case .keyNotFound(let k, let c): return k.stringValue + c.debugDescription; case .dataCorrupted(let c): return c.debugDescription; case .typeMismatch(let t, let c): return "\(t)" + c.debugDescription; default: return "other" } }
func errorKey(_ a: DecodingError) -> String { if case .keyNotFound(let k, _) = a { return k.stringValue }; return "none" }
func throwIt(_ a: String) throws { throw DecodingError.dataCorrupted(context(a)) }
func catchIt(_ a: String) -> String { do { try throwIt(a) } catch DecodingError.dataCorrupted(let c) { return c.debugDescription } catch { return "other" }; return "none" }
func encodeSeconds() -> String { encoded(.secondsSince1970) }
func encodeText() -> String { encoded(.iso8601) }
func encodeOwn() -> String { encoded(.custom { _, e in var c = e.singleValueContainer(); try c.encode("own") }) }
func pauseNumber(_ a: DispatchTimeInterval) -> Int { switch a { case .seconds(let n): return n; case .milliseconds(let n): return n * 10; case .never: return -1; default: return 0 } }
func makePause(_ n: Int) -> Bool { DispatchTimeInterval.seconds(n) == .milliseconds(n * 1000) }

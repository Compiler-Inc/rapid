// Each form of a test, a suite and a check that the library offers.
import Testing
import Foundation
import Foundation
struct Oops: Error, Equatable { let n: Int }
enum Kind: CaseIterable { case one, two, three }
extension Tag { @Tag static var slow: Self }

@Test func plain() { #expect(1 + 1 == 2) }
@Test("a name") func named() async throws { try await Task.sleep(nanoseconds: 1000); #expect(true) }
@Test func fails() { let a = 3; #expect(a == 4, "not four") }
@Test func throwsError() throws { throw Oops(n: 3) }
@Test func expectsThrow() { #expect(throws: Oops.self) { throw Oops(n: 1) } }
@Test func expectsExact() { #expect(throws: Oops(n: 2)) { throw Oops(n: 1) } }
@Test func required() throws { let x: Int? = nil; let y = try #require(x); #expect(y == 1) }
@Test func requiredGood() throws { let x: Int? = 4; let y = try #require(x); #expect(y == 4) }
@Test(arguments: [1, 2, 3]) func arguments(_ n: Int) { #expect(n < 3) }
@Test(arguments: Kind.allCases, ["a", "b"]) func two(kind: Kind, text: String) async { #expect(!text.isEmpty) }
@Test(arguments: zip([1, 2], ["x", "y"])) func zipped(_ n: Int, _ s: String) { #expect(n > 0 && s.count == 1) }
@Test(.disabled("not now")) func disabled() { Issue.record("no") }
@Test(.tags(.slow), .enabled(if: true)) @MainActor func onMain() { MainActor.assertIsolated() }
@Test func records() { Issue.record("a note") }
@Test func known() { withKnownIssue { #expect(Bool(false)) } }

@Suite("Group") struct Group {
    let start: Int
    init() { start = 5 }
    @Test func inside() { #expect(start == 5) }
    @Test static func onType() { #expect(Bool(true)) }
    @Test mutating func changes() { #expect([1, 2].contains(2)) }
    @Suite struct Nested { @Test func deep() async { await confirmation { $0() } } }
}
final class Owner { var n = 1; deinit {}
    @Test func inClass() { n += 1; #expect(n == 2) }
}
actor Lonely { var n = 1; @Test func inActor() { n += 1; #expect(n == 2) } }

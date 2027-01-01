import Testing

struct Wallet: Equatable {
    var coins = 0
    enum Fault: Error, Equatable { case empty, tooMuch(Int) }
    mutating func take(_ n: Int) throws -> Int {
        guard coins > 0 else { throw Fault.empty }
        guard n <= coins else { throw Fault.tooMuch(n - coins) }
        coins -= n
        return coins
    }
}

extension Tag { @Tag static var money: Self }

@Test func adds() {
    let a = 2, b = 3
    #expect(a + b == 5)
    #expect([a, b].contains(3))
}

@Test("A name of its own", .tags(.money)) func takes() throws {
    var w = Wallet(coins: 5)
    #expect(try w.take(2) == 3)
    let left = try #require(Optional(w.coins))
    #expect(left == 3, "what is left")
}

@Test(arguments: [1, 2, 3]) func isSmall(_ n: Int) { #expect(n < 4) }
@Test(arguments: zip(["a", "bb"], [1, 2])) func hasLength(_ s: String, n: Int) { #expect(s.count == n) }

@Suite("Wallets") struct Wallets {
    var w = Wallet(coins: 1)

    @Test func throwsWhenEmpty() {
        #expect(throws: Wallet.Fault.empty) {
            var none = Wallet()
            _ = try none.take(1)
        }
        #expect(throws: (any Error).self) { var one = w; _ = try one.take(9) }
    }

    @Test mutating func waits() async throws {
        await Task.yield()
        #expect(try w.take(1) == 0)
    }

    @Test func isWrong() { #expect(w.coins == 2) }
    @Test(.disabled("not now")) func isOff() { Issue.record("runs") }
    @Test @MainActor func onMain() { #expect(w == Wallet(coins: 1)) }

    @Suite struct Inner {
        @Test static func ofTheType() { #expect(Bool(true)) }
        @Test func needs() throws { _ = try #require(nil as Int?) }
    }
}

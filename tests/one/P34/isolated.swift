// Conformances that hold on one actor, and those that check it at run time.
protocol P { func p() -> Int }
@MainActor protocol M { func m() -> Int }
@MainActor final class View: @MainActor P { func p() -> Int { 1 } }
@MainActor struct Shape: @MainActor P, M { func p() -> Int { 2 }; func m() -> Int { 3 } }
@MainActor final class Checks: @preconcurrency P { func p() -> Int { 5 } }
final class Sure: @unchecked Sendable, P { func p() -> Int { 6 } }

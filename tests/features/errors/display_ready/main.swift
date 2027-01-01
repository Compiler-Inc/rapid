import Foundation

struct Paid: Graded {
    var severity: Severity { .blocked(.update) }
    var text: String { "Update first" }
    var code: String? { "E7" }
}
struct Odd: Error {}
enum Signal: TroubleCarrier, Equatable {
    case trouble(Trouble)
    case beep
}
let all: [any Error] = [
    Paid(), Odd(), CancellationError(), URLError(.notConnectedToInternet), URLError(.timedOut), URLError(.cancelled),
    URLError(.badURL),
]
for error in all {
    let t = Trouble(error)
    print(t.severity, t.text, t.code ?? "-", t.offer.map { "\($0)" } ?? "none", t.isPassing)
}
print(Trouble(Odd()) == Trouble(severity: .lasting, text: "It broke."), Trouble(Paid()) == Trouble(Odd()))
print(Signal.trouble(Trouble(Odd())) == Signal.beep)

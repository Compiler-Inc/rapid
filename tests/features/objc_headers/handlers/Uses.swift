import Foundation

func run() async throws {
    let net = Net()
    var sum = 0
    net.eachUp(to: 10) { i, stop in
        sum += i
        if i == 4 { stop.pointee = true }
    }
    net.map = { $0 * 2 }
    print(sum, net.map!(21), net.map?(1) ?? 0)
    net.fetchName("a") { text, error in print(text ?? "nil", error == nil) }
    net.fetchName("") { text, error in print(text ?? "nil", (error as NSError?)?.code ?? 0) }
    net.last = { print($0, $1) }
    net.finish { text, ok in print(text, ok) }
    net.finish(nil)
    print(try await net.fetchName("x"))
    do { print(try await net.fetchName("")) } catch { print("failed", (error as NSError).code) }
    await net.wait()
}

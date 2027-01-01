import Foundation

final class Ref {
    let value = 40
}

func apply<T: AnyObject>(_ relay: Relay<T>, _ item: T, _ action: @escaping (T?) -> Int) -> Int {
    relay.pass(item, to: action)
}

func check(_ bonus: Int) -> Int {
    apply(Relay<Ref>(), Ref()) { $0?.value ?? bonus }
}

func roundTrip<T: AnyObject>(_ relay: Relay<T>, _ item: T) -> Bool {
    let echo: (T?) -> T? = relay.echo()
    return echo(item) === item && echo(nil) == nil
}

print(check(2))
print(roundTrip(Relay<Ref>(), Ref()))

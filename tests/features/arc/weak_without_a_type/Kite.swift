final class Kite {
    var height = 4
}

func now<R>(_ body: () -> R) -> R { body() }

final class Holder {
    var kite: Kite? = Kite()
}

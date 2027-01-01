/// A method of a main-actor class next to a stored function that belongs to nobody.
@MainActor
struct Header {
    let pages: Pages
    let actions: Actions

    func leading(canGoBack: Bool) -> Button {
        Button(canGoBack ? "back" : "close", action: canGoBack ? pages.back : actions.close)
    }

    func trailing(closes: Bool) -> Button {
        Button("trailing", action: closes ? actions.close : pages.note)
    }

    func chosen(_ at: Int) -> Button {
        #if swift(>=6)
        return Button("chosen \(at)", action: at == 0 ? pages.note : at == 1 ? actions.close : pages.back)
        #else
        let other: () -> Void = at == 1 ? actions.close : pages.back
        return Button("chosen \(at)", action: at == 0 ? pages.note : other)
        #endif
    }

    func run(_ canGoBack: Bool) {
        #if swift(>=6)
        let step = canGoBack ? pages.back : actions.close
        #else       // the stock compiler finds no type for it in language mode 5
        let step: () -> Void = canGoBack ? pages.back : actions.close
        #endif
        step()
        now(canGoBack ? pages.note : actions.close)
        let named: () -> Void = canGoBack ? actions.close : actions.home
        named()
        onMain(canGoBack ? pages.note : actions.ping)
    }
}

/// Outside of every actor: @Sendable and `throws`.
func outside(_ first: Bool, _ actions: Actions) {
    let one = first ? actions.close : actions.ping
    one()
    let two = first ? shout : actions.close
    two()
    let work = first ? actions.save : actions.count
    for n in 1...2 {
        do { print("work", try work(n)) } catch let e as Refused { print("refused at", e.at) } catch { print("other") }
    }
}

// The driver runs on the main thread, and says so in both language modes.
MainActor.assumeIsolated {
    let pages = Pages()
    let actions = Actions(
        close: { print("closed") },
        ping: { print("ping") },
        home: { pages.open("home again") },
        save: { n in
            if n == 2 { throw Refused(at: n) }
            return n * 10
        },
        count: { $0 + 100 }
    )
    let header = Header(pages: pages, actions: actions)
    pages.open("one")
    pages.open("two")
    header.leading(canGoBack: true).press()
    header.leading(canGoBack: false).press()
    header.trailing(closes: true).press()
    header.trailing(closes: false).press()
    for at in 0...2 { header.chosen(at).press() }
    header.run(false)
    header.run(true)
    outside(true, actions)
    outside(false, actions)
    print(pages.stack, pages.log)
}

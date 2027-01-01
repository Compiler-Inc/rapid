func joinBasic(_ head: String, _ tail: Substring) -> String {
    return String(head + tail)
}

func joinDrop(_ head: String, _ body: String, limit: Int) -> String {
    var skip = 2
    let combined: String = {
        if head.count < limit {
            skip += head.count
            return String(head + body.dropFirst(skip))
        } else {
            return head + "\n" + body.dropFirst(skip)
        }
    }()
    return combined
}

func joinChained(_ prefix: String, _ mid: String, _ rest: Substring) -> String {
    let wrapped = String(prefix + mid)
    return String(wrapped + rest)
}

func run() {
    print(joinBasic("ab", "12345"[...]))
    print(joinBasic("", "xyz".dropFirst(1)))
    print(joinDrop("hi:", "0123456789", limit: 10))
    print(joinDrop("longlabel", "0123456789", limit: 5))
    print(joinChained("p-", "q-", "r-s-t".dropFirst(2)))
}

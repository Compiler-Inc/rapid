protocol BaseRunner {
    static func run()
}

extension BaseRunner {
    static func main() {
        print("sync")
    }
}

protocol AsyncRunner: BaseRunner {
    static func run() async
}

extension AsyncRunner {
    static func main() async {
        await Self.run()
    }
}

@main
struct App: AsyncRunner {
    static func run() {
        print("sync")
    }
    static func run() async {
        print("async")
    }
}

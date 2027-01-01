protocol Receiver {
    func call(_ pair: (Int, Int), _ work: @escaping @Sendable () async -> Int) async -> Int
}

protocol IsolatedReceiver {
    func call(_ pair: (Int, Int), _ work: @escaping @MainActor @Sendable () async -> Int) async -> Int
}

struct Probe: Receiver, IsolatedReceiver {
    func call(_ pair: (Int, Int), _ work: @escaping @isolated(any) @Sendable () async -> Int) async -> Int {
        await work() + pair.0 + pair.1
    }
}

func plain(_ receiver: any Receiver) async -> Int {
    await receiver.call((1, 2)) { 39 }
}

func isolated(_ receiver: any IsolatedReceiver) async -> Int {
    await receiver.call((2, 4)) { 50 }
}

print(await plain(Probe()))
print(await isolated(Probe()))

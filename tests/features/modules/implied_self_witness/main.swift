import Events

final class Counter: Feed {
    var count = 3
    func attach<S: Sink>(_ sink: S) where S.Owner == Counter {
        sink.accept(self)
    }
}

func apply<F: Feed>(_ feed: F, _ run: @escaping (F) -> Void) {
    feed.attach(Handler(run))
}

let counter = Counter()
counter.observe { $0.count += 8 }
print(counter.count)
apply(counter) { $0.count *= 2 }
print(counter.count)

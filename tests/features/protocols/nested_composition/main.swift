enum Stream {
    struct Sample {
        let n: Int
    }
}

extension Stream.Sample: Channel.Duplex {
    init(receiving value: Int) { n = value }
    var outgoing: Int { n + 1 }
}

func roundTrip<T: Channel.Duplex>(_ type: T.Type, _ n: Int) -> Int {
    let received: T = Channel.Relay.receive(n)
    return Channel.Relay.send(received)
}

print(roundTrip(Stream.Sample.self, 6))
let sample: any Channel.Duplex = Stream.Sample(receiving: 9)
print(sample.outgoing)

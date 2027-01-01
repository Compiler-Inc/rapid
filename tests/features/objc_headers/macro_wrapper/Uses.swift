import Foundation

final class Sink: NSObject, Receiver {
    func receive(_ x: Int) -> Int { x * 3 }
}

func run() {
    let box = Box(value: 7)
    let session = Session(start: 10)
    let host = ForwardHost()
    let sink = Sink()
    host.receiver = sink
    print(box.value, box.doubleValue())
    print(session.onStep(5), session.tag(), session.ping(4), session.bonus(2))
    print(host.notify(6))
    let listener: any Listener = session
    let marker: any Marker = session
    let ping: any Ping = session
    print(listener.onStep(1), marker.tag(), ping.ping(2))
}

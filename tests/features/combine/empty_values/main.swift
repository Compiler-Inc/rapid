let signals = Signals()
signals.taps.send()
signals.taps.send(())
print(signals.log.sorted())
signals.stop()

var hits = 0
direct { hits += 1 }
let again = kept(()) { hits += 10 }
again()
again()
print(hits, text(of: ()) { "empty" })
do { print(try text(of: ()) { throw Late() }) } catch { print("late", error) }
finish(.success(())) { if case .success = $0 { print("ok") } }
finish(.failure(Late())) { if case .failure(let error) = $0 { print(error) } }
print(await later(()) { 7 }, [(), ()].map { 3 })

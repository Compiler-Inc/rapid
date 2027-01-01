let (events, signal) = Channel<Void>.open()
signal(())
signal(())
print(events.count)

let (numbers, send) = Channel<Int>.open()
send(123)
print(numbers.count, numbers.latest ?? 0)

let (_, transform) = echo("value")
print(transform("changed"))

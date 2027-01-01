@concurrent func nested() async -> [Bool] {
    [await Store.Item().place(), await Store.Kind.place(), await Store.place(), await Free.Inner().place(),
     await Free().place(), await Free.Added().place(), await Plain.Inner().place()]
}

@concurrent func apart() async -> [Bool] {
    [await Note().place(), await Note().own(), await Node().place(), await Leaf().place(), await Fault.broken.place(),
     await CancellationError().place(), await "a".place()]
}

@concurrent func sum() async -> Int { await Store().sum() }

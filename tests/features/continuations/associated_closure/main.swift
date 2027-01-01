print(try await Lookup(value: 23).result)
do {
    print(try await Lookup(value: nil).result)
} catch Lookup.Failure.missing {
    print("missing")
}

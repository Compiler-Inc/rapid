let directory = Directory(open: true, names: ["ann", "bert", "cleo"])
print(await outcome(of: ["cleo", "ann"], in: directory))
print(await outcome(of: ["ann", "zed", "bert"], in: directory))
print(await outcome(of: ["ann"], in: Directory(open: false, names: [])))
print(await firstPosition(of: "bert", in: directory) ?? -1)
print(await firstPosition(of: "dora", in: directory) ?? -1)
do {
    print(try await positions(of: ["bert", "bert"], in: directory))
    print(try await positions(of: ["none"], in: directory))
} catch {
    print("caught \(error)")
}

let w = Writer()
print((try? w.run(false)) ?? "bad")
do {
    _ = try w.run(true)
    print("unreachable")
} catch {
    print(describeReported(error))
}

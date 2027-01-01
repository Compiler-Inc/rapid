let coord = Coordinator(
    transport: LiveTransport(prefix: "t"),
    backup: LiveTransport(prefix: "b"),
    wrapper: Wrapper(box: Box(tag: "w")),
    choice: .one(Box(tag: "c")),
    handler: { $0 * 10 }
)
print(try await coord.runInside())
#if !swift(>=6)
print(try await runOutside(coord))
#endif

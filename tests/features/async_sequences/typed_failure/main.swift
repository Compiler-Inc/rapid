if #available(macOS 15, iOS 18, *) {
    print(await run(4))
    print(await run(0))
    do { print(try await pass(3)) } catch { print(error) }
    do { print(try await pass(9)) } catch { print(error) }
}

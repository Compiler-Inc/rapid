print(await describe(4), await describe(-4))
print(await maybe(1) as Any, await maybe(-1) as Any)
print(try await typed(5))
do { _ = try await typed(-2) } catch { print(error) }
do { _ = try await typed(200) } catch { print(error == .high) }
print(await useGeneric())
print(await bridge { (f: @escaping @Sendable (Bool) -> Void) in f(true) })

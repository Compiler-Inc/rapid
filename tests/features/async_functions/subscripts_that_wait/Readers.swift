func all(_ s: any Source, _ i: Int) async -> String {
    do {
        return "\(try await s[i]) \(try await s.name) \(try s[now: i]) \(s[name: i])"
    } catch let e as Missing {
        return "missing \(e.place)"
    } catch {
        return "another error"
    }
}

func orElse(_ s: any Source) async -> String {
    "\((try? await s[0]) ?? -1) \((try? await s.name) ?? "-") \((try? s[now: 5]) ?? -2)"
}

func sum<T: Source>(_ s: T, _ i: Int) async -> Result<Int, any Error> {
    do { return .success(try await s[i] + (try s[now: 0])) } catch { return .failure(error) }
}

func through(_ r: Room?) async -> String {
    "\(await r?["a"] ?? "-") \((try? await r?.source.name) ?? "none") \((try? await r?.next?.source[0]) ?? -5)"
}

func inClosure(_ s: any Source) async throws -> [Int] {
    let read = { (i: Int) in try await s[i] }
    return [try await read(0), try await s[1]]
}

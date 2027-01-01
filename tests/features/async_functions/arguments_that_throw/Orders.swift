func plain(_ n: Int) -> String {
    var text = ""
    let none: Int? = nil
    do { text += "\(try none ?? number(n)) " } catch { text += "e1 " }
    do { text += "\(try yes(1) && yes(n)) " } catch { text += "e2 " }
    do { text += "\(try !yes(1) || yes(n)) " } catch { text += "e3 " }
    do { text += "\(try take(true, number(n))) " } catch { text += "e4 " }
    do { text += "\(try pass(number(n) + 1)) " } catch { text += "e5 " }
    do { text += "\(try take(n < 9, (try? number(n)) ?? 7)) " } catch { text += "e6 " }
    let missing: Label? = nil
    do { text += "\(try (missing ?? label(n)).d) " } catch { text += "e7 " }
    return text + "\((try? none ?? number(n)) ?? -1) \((try? take(true, number(n))) ?? -2)"
}

func when<T>(_ condition: Bool, _ value: @autoclosure () async throws -> T) async rethrows -> T? {
    condition ? try await value() : nil
}

func late(_ n: Int) async -> String {
    var text = ""
    let first: Int?
    do { first = try await when(true, try await lateNumber(n)) } catch { first = -9 }
    text += "\(first!) "
    do { text += "\(try await when(true, await [lateNumber(1), lateNumber(n)])!) " } catch { text += "e2 " }
    do { text += "\(try await when(false, await lateNumber(n)) ?? -5) " } catch { text += "e3 " }
    return text + "\(await when(true, 4)!)"
}

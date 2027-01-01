import Foundation

func catchCode(_ body: () async throws -> Void) async -> Int {
    do { try await body(); return 0 } catch { return (error as NSError).code }
}

func catchSync(_ body: () throws -> Void) -> Int {
    do { try body(); return 0 } catch { return (error as NSError).code }
}

func run() async throws {
    let m = AbiMatrix()

    // 1. voidFalse
    print("voidFalse",
          await catchCode { try await m.voidFalse(0) },
          await catchCode { try await m.voidFalse(2) })

    // 2. voidTrue
    print("voidTrue",
          await catchCode { try await m.voidTrue(0) },
          await catchCode { try await m.voidTrue(2) })

    // 3. countFalse (3-arg deleteObjectsOfType shape)
    print("countFalse",
          try await m.countFalse(0),
          await catchCode { _ = try await m.countFalse(2) })

    // 4. countFlagSecond
    print("countFlagSecond",
          try await m.countFlagSecond(0),
          await catchCode { _ = try await m.countFlagSecond(2) })

    // 5. valueTrue
    print("valueTrue",
          try await m.valueTrue(0),
          await catchCode { _ = try await m.valueTrue(2) })

    // 6. pairFalse (4-arg tuple result)
    let p = try await m.pairFalse(0)
    print("pairFalse", p.0, p.1,
          await catchCode { _ = try await m.pairFalse(2) })

    // 7. argZeroIgnored (LAContext shape: returns Bool!)
    print("argZeroIgnored",
          try await m.argZeroIgnored(0),
          try await m.argZeroIgnored(1),
          await catchCode { _ = try await m.argZeroIgnored(2) })

    // 8. errFirst (SKTextureAtlas shape)
    print("errFirst",
          try await m.errFirst(0),
          await catchCode { _ = try await m.errFirst(1) })

    // 9. errFirstFlagSecond
    print("errFirstFlagSecond",
          try await m.errFirstFlagSecond(0),
          await catchCode { _ = try await m.errFirstFlagSecond(2) })

    // 10-17. sync swift_error matrix
    print("errZeroUInt",
          try m.errZeroUInt(0),
          catchSync { _ = try m.errZeroUInt(1) })
    print("errZeroBool",
          catchSync { try m.errZeroBool(0) },
          catchSync { try m.errZeroBool(1) })
    print("errNonzeroBool",
          catchSync { try m.errNonzeroBool(0) },
          catchSync { try m.errNonzeroBool(1) })
    print("errNonzeroInt",
          catchSync { try m.errNonzeroInt(0) },
          catchSync { try m.errNonzeroInt(1) })
    print("errNonnullUInt",
          try m.errNonnullUInt(0),
          try m.errNonnullUInt(1),
          catchSync { _ = try m.errNonnullUInt(2) })
    print("errNonnullEnum",
          (try m.errNonnullEnum(0)).rawValue,
          catchSync { _ = try m.errNonnullEnum(1) })
    var got = 0
    print("innerError",
          catchSync { try m.innerError(0) { got = $0 } },
          got,
          catchSync { try m.innerError(1) { got = $0 } })
    print("errNullObj",
          try m.errNullObj(0),
          catchSync { _ = try m.errNullObj(1) })
}

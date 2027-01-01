struct Stop: Error {}

/// Every pair of functions that differ in @Sendable, in the actor or in throwing, for which the stock compiler finds a type.
/// The names say what a function is: a of the main actor, s @Sendable, t throws, p nothing of it.
@MainActor func pairs(_ c: Bool, _ s: @escaping @Sendable () -> Void, _ p: @escaping () -> Void, _ a: @escaping @MainActor () -> Void,
                      _ `as`: @escaping @MainActor @Sendable () -> Void, _ at: @escaping @MainActor () throws -> Void,
                      _ ats: @escaping @MainActor @Sendable () throws -> Void, _ ts: @escaping @Sendable () throws -> Void,
                      _ t: @escaping () throws -> Void) {
    #if swift(>=6)
    do { let x = c ? `at` : `s`; print("at s", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `s` : `at`; print("s at", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `at` : `t`; print("at t", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `t` : `at`; print("t at", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `a` : `t`; print("a t", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `t` : `a`; print("t a", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `ats` : `s`; print("ats s", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `s` : `ats`; print("s ats", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `ats` : `t`; print("ats t", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `t` : `ats`; print("t ats", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `as` : `p`; print("as p", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `p` : `as`; print("p as", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `at` : `a`; print("at a", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `a` : `at`; print("a at", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `as` : `a`; print("as a", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `a` : `as`; print("a as", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `at` : `as`; print("at as", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `as` : `at`; print("as at", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `ats` : `as`; print("ats as", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `as` : `ats`; print("as ats", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `a` : `p`; print("a p", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `p` : `a`; print("p a", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `s` : `p`; print("s p", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `p` : `s`; print("p s", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `ts` : `t`; print("ts t", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `t` : `ts`; print("t ts", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `ts` : `s`; print("ts s", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `s` : `ts`; print("s ts", type(of: x)); try x() } catch { print("caught") }
    #else
    do { let x = c ? `at` : `p`; print("at p", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `p` : `at`; print("p at", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `at` : `s`; print("at s", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `s` : `at`; print("s at", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `at` : `ts`; print("at ts", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `ts` : `at`; print("ts at", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `a` : `ts`; print("a ts", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `ts` : `a`; print("ts a", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `a` : `t`; print("a t", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `t` : `a`; print("t a", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `ats` : `p`; print("ats p", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `p` : `ats`; print("p ats", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `ats` : `s`; print("ats s", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `s` : `ats`; print("s ats", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `ats` : `t`; print("ats t", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `t` : `ats`; print("t ats", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `as` : `p`; print("as p", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `p` : `as`; print("p as", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `as` : `ts`; print("as ts", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `ts` : `as`; print("ts as", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `at` : `a`; print("at a", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `a` : `at`; print("a at", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `as` : `a`; print("as a", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `a` : `as`; print("a as", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `at` : `as`; print("at as", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `as` : `at`; print("as at", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `ats` : `as`; print("ats as", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `as` : `ats`; print("as ats", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `a` : `s`; print("a s", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `s` : `a`; print("s a", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `s` : `p`; print("s p", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `p` : `s`; print("p s", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `ts` : `t`; print("ts t", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `t` : `ts`; print("t ts", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `ts` : `p`; print("ts p", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `p` : `ts`; print("p ts", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `ts` : `s`; print("ts s", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `s` : `ts`; print("s ts", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `t` : `s`; print("t s", type(of: x)); try x() } catch { print("caught") }
    do { let x = c ? `s` : `t`; print("s t", type(of: x)); try x() } catch { print("caught") }
    #endif
}

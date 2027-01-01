import Foundation

func ofArray(_ a: NSMutableArray) -> (add: (Any) -> Void, clear: () -> Void, has: (Any) -> Bool) {
    (a.add, a.removeAllObjects, a.contains)
}

func ofProtocol(_ r: any Ringing) -> (ring: (Int) -> String, quiet: () -> Void) { (r.ring, r.quiet) }

func ofText(_ s: NSString) -> (String) -> String { s.appending }

func ofDynamic(_ b: Bell) -> (Double, String?) -> String? { b.swing }

func throwing(_ b: Bell) -> (Int) throws -> String { b.fail }

func perhaps(_ b: Bell?) -> ((Int) throws -> String)? { b?.fail }

func apply(_ work: () -> Void) { work(); work() }

@MainActor var made = 0
@MainActor func make() -> NSMutableArray { made += 1; return NSMutableArray(array: [1, 2]) }

@MainActor func once() -> Int {
    let add: (Any) -> Void = make().add
    add(3); add(4)
    return made
}

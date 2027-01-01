import Foundation
struct E: Error {}
func eq(_ x: Error, _ y: Error) -> Bool {
    switch (x, y) {
    case (let e as NSError, let f as NSError):
        return e.domain == f.domain && e.code == f.code
    }
}
print(eq(E(), E()))

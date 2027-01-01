import Foundation

final class Controller {
    let box = BatchBox()
    var count = 0

    func update() {
        box.performUpdates({
            count += 1
        }, completion: { finished in
            if finished {
                self.count += 10
            }
        })
        runNoEscapeOptionalBlock {
            count += 100
        }
    }
}

func run() {
    let c = Controller()
    c.update()
    print(c.count)
}

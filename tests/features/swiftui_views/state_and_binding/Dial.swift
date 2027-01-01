import SwiftUI

struct Dial: View {
    @Binding var value: Int
    let step: Int

    func turnUp() {
        value += step
    }

    func turnDown(times: Int) {
        for _ in 0..<times {
            value -= step
        }
    }

    var body: some View {
        Color.red.frame(width: CGFloat(value), height: 10)
    }
}

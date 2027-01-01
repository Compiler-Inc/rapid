import SwiftUI

struct Plaque: View {
    let width: CGFloat

    var body: some View {
        Color.brown
            .frame(width: width, height: 20)
            .framed(inset: 6)
    }
}

struct DoublePlaque: View {
    var body: some View {
        Plaque(width: 33)
            .framed(inset: 1, rule: 10)
    }
}

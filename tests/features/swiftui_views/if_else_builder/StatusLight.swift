import SwiftUI

enum Phase {
    case idle
    case busy(progress: CGFloat)
    case failed(code: Int)
}

struct StatusLight: View {
    let ready: Bool

    var body: some View {
        if ready {
            Color.green.frame(width: 50, height: 10)
        } else {
            Rectangle().frame(width: 20, height: 60)
        }
    }
}

struct PhaseBar: View {
    let phase: Phase

    var body: some View {
        switch phase {
        case .idle:
            Color.gray.frame(width: 8, height: 8)
        case .busy(let progress):
            Color.blue.frame(width: 100 * progress, height: 12)
        case .failed(let code):
            Rectangle().frame(width: 30, height: CGFloat(code))
        }
    }
}

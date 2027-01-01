import SwiftUI

struct StatusPanel: View {
    let ready: Bool
    let phase: Phase
    let extra: CGFloat?

    var body: some View {
        VStack(spacing: 0) {
            StatusLight(ready: ready)
            PhaseBar(phase: phase)
            if let extra {
                Color.red.frame(width: 5, height: extra)
            }
            if !ready {
                Color.yellow.frame(width: 90, height: 1)
            }
        }
    }
}

import SwiftUI

struct Pose {
    var angle = 0.0
    var scale = 1.0
}

struct Shake: View {
    var hidden: Bool
    var strong: Bool
    var body: some View {
        Text("a").keyframeAnimator(initialValue: hidden ? 1.0 : 0.5, trigger: hidden) { part, value in
            part.opacity(value).scaleEffect(strong ? 1 - value : 1)
        } keyframes: { _ in
            MoveKeyframe(0.5)
            LinearKeyframe(0.1, duration: 1)
            if hidden {
                LinearKeyframe(0.0, duration: 0.1)
            } else if strong {
                CubicKeyframe(1.0, duration: 2)
            } else {
                SpringKeyframe(1.0, duration: 1, spring: .smooth(duration: 1))
            }
        }
        .onAppear {}
        .onChange(of: hidden) {}
    }
}

struct Turn: View {
    var strong: Bool
    var body: some View {
        Text("b").keyframeAnimator(initialValue: Pose(), trigger: strong) { part, pose in
            part.rotationEffect(.degrees(pose.angle)).scaleEffect(pose.scale)
        } keyframes: { _ in
            KeyframeTrack(\.angle) {
                if strong { LinearKeyframe(30, duration: 0.1) } else { CubicKeyframe(10, duration: 0.2) }
                LinearKeyframe(0, duration: 0.1)
            }
            KeyframeTrack(\.scale) { SpringKeyframe(1.2) }
        }
    }
}

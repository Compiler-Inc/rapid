import SwiftUI

struct ScaledSample: View {
    @ScaledMetric(relativeTo: .largeTitle) private var headingSize = 36
    @ScaledMetric(relativeTo: .title) private var captionSize = 26

    var body: some View {
        Text("ok")
            .font(.system(size: headingSize))
            .frame(minWidth: captionSize)
    }
}

print("ok")

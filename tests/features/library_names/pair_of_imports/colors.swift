import SwiftUI

/* The module that the name stands for declares these in another one, which it exports. */
func warm() -> SwiftUI.Color { SwiftUI.Color.red }
func isWarm(_ color: Color) -> Bool { color == SwiftUI.Color.red }
func corner() -> SwiftUI.Alignment { SwiftUI.Alignment.topLeading }

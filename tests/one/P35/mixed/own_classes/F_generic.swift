import Foundation
import CoreGraphics

func generic<T: Named>(_ n: T) { n.title = "g"; note(n.title); note(n.size) }

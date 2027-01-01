import Foundation
func seen(_ s: String) { print(s, pthread_main_np()) }
@globalActor actor Other { static let shared = Other() }

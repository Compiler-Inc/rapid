import MapKit
import SwiftUI

struct Camera {
    var position: MapCameraPosition
    var named: MapKit.MapCameraPosition

    func isAutomatic() -> Bool { position == MapCameraPosition.automatic }
    func isSame() -> Bool { position == named }
}

func makeCamera() -> Camera {
    Camera(position: .automatic, named: MapKit.MapCameraPosition.userLocation(fallback: .automatic))
}

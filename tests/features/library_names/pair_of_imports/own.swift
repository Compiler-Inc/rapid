import MapKit

/* This file does not import the second module of the pair, so the name is free here. */
enum Screen {
    struct MapCameraPosition { var zoom = 3 }
    static func zoom() -> Int { MapCameraPosition().zoom }
}

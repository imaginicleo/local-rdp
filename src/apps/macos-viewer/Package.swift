// swift-tools-version: 5.9
import PackageDescription

let package = Package(
    name: "LocalRDPViewer",
    platforms: [.macOS(.v13)],
    products: [
        .executable(name: "LocalRDPViewer", targets: ["LocalRDPViewer"])
    ],
    targets: [
        .executableTarget(
            name: "LocalRDPViewer",
            path: "Sources/LocalRDPViewer",
            linkerSettings: [
                .linkedFramework("AppKit"),
                .linkedFramework("Metal"),
                .linkedFramework("MetalKit"),
                .linkedFramework("VideoToolbox"),
                .linkedFramework("CoreMedia"),
                .linkedFramework("CoreVideo"),
                .linkedFramework("AVFoundation")
            ]
        )
    ]
)

// swift-tools-version: 5.9
import PackageDescription

let package = Package(
    name: "LocalRDPServer",
    platforms: [
        .macOS(.v13)
    ],
    products: [
        .executable(name: "LocalRDPServer", targets: ["LocalRDPServer"])
    ],
    targets: [
        .target(
            name: "RDPCoreCpp",
            path: "Sources/RDPCoreCpp",
            publicHeadersPath: "c_include"
        ),
        .target(
            name: "ObjCBridge",
            dependencies: ["RDPCoreCpp"],
            path: "Sources/ObjCBridge",
            publicHeadersPath: "include",
            linkerSettings: [
                .linkedFramework("CoreGraphics"),
                .linkedFramework("Foundation"),
                .linkedFramework("IOKit"),
                .linkedFramework("Security")
            ]
        ),
        .executableTarget(
            name: "LocalRDPServer",
            dependencies: ["ObjCBridge", "RDPCoreCpp"],
            path: "Sources/LocalRDPServer",
            linkerSettings: [
                .linkedFramework("ScreenCaptureKit"),
                .linkedFramework("VideoToolbox"),
                .linkedFramework("CoreMedia"),
                .linkedFramework("CoreVideo"),
                .linkedFramework("CoreGraphics"),
                .linkedFramework("ApplicationServices"),
                .linkedFramework("AppKit"),
                .linkedFramework("IOKit"),
                .linkedFramework("Security")
            ]
        )
    ],
    cxxLanguageStandard: .cxx2b
)

// swift-tools-version: 5.9
import PackageDescription
import Foundation

let brewPrefix = FileManager.default.fileExists(atPath: "/opt/homebrew/opt/libmtp")
    ? "/opt/homebrew"
    : "/usr/local"

let package = Package(
    name: "YamaNXMac",
    platforms: [
        .macOS(.v14)
    ],
    products: [
        .executable(name: "YamaNXMac", targets: ["YamaNXMac"])
    ],
    targets: [
        .target(
            name: "CLibMTP",
            path: "Sources/CLibMTP",
            publicHeadersPath: "include",
            cSettings: [
                .unsafeFlags([
                    "-I\(brewPrefix)/opt/libmtp/include"
                ])
            ],
            linkerSettings: [
                .unsafeFlags([
                    "-L\(brewPrefix)/opt/libmtp/lib",
                    "-Xlinker", "-rpath", "-Xlinker", "@executable_path/../Frameworks",
                    "-Xlinker", "-rpath", "-Xlinker", "\(brewPrefix)/opt/libmtp/lib"
                ]),
                .linkedLibrary("mtp"),
                .linkedLibrary("z")
            ]
        ),
        .executableTarget(
            name: "YamaNXMac",
            dependencies: ["CLibMTP"],
            path: "Sources/YamaNXMac",
            linkerSettings: [
                .linkedLibrary("z")
            ]
        ),
        .testTarget(
            name: "YamaNXMacTests",
            dependencies: ["YamaNXMac"],
            path: "Tests/YamaNXMacTests"
        )
    ]
)

// swift-tools-version: 5.9

import PackageDescription

let package = Package(
    name: "Push",
    platforms: [
        .iOS(.v15),
    ],
    products: [
        .library(
            name: "Push",
            targets: ["Push"]
        ),
    ],
    targets: [
        .target(name: "Push"),
    ]
)

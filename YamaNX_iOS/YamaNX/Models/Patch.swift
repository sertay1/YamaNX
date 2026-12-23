import Foundation

public struct Patch: Identifiable, Hashable, Codable {
    public var id: String { titleId }
    public let name: String
    public let titleId: String
    public let url: String
    public let yapimci: String
    public let patchVersion: String
    public let size: String
    public let description: String
    public let hdCoverUrl: String?
    public let sha256: String
    public let originalIndex: Int
    public let sizeBytes: Int64
    
    public var isFavorited: Bool = false
    public var isInstalled: Bool = false
    public var ratingAvg: Double = 0.0
    public var ratingCount: Int = 0

    public var hdCoverURL: URL? {
        guard let raw = hdCoverUrl, !raw.isEmpty else { return nil }
        return URL(string: raw)
    }

    public var fallbackCoverURL: URL? {
        URL(string: "https://raw.githubusercontent.com/sertay1/YamaNX-Covers/main/\(titleId).jpg")
    }
    
    public init(
        name: String,
        titleId: String,
        url: String,
        yapimci: String,
        patchVersion: String,
        size: String,
        description: String = "",
        hdCoverUrl: String? = nil,
        sha256: String = "",
        originalIndex: Int,
        sizeBytes: Int64,
        isFavorited: Bool = false,
        isInstalled: Bool = false,
        ratingAvg: Double = 0.0,
        ratingCount: Int = 0
    ) {
        self.name = name
        self.titleId = titleId
        self.url = url
        self.yapimci = yapimci
        self.patchVersion = patchVersion
        self.size = size
        self.description = description
        self.hdCoverUrl = hdCoverUrl
        self.sha256 = sha256
        self.originalIndex = originalIndex
        self.sizeBytes = sizeBytes
        self.isFavorited = isFavorited
        self.isInstalled = isInstalled
        self.ratingAvg = ratingAvg
        self.ratingCount = ratingCount
    }
}

public struct PatchReview: Identifiable, Hashable {
    public let id: String
    public let name: String
    public let text: String
    public let stars: Int
    public let ts: Double
    public let isStaff: Bool

    public init(id: String, name: String, text: String, stars: Int, ts: Double, isStaff: Bool) {
        self.id = id
        self.name = name
        self.text = text
        self.stars = stars
        self.ts = ts
        self.isStaff = isStaff
    }
}
